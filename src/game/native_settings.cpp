#include "native_settings.hpp"
#include "core/native_ui.hpp"
#include "native_cloud_layout.hpp"
#include "native_settings_internal.hpp"
#include <algorithm>
#include <array>
#include <atomic>

namespace sandloader {
using namespace native_settings_detail;
namespace {
XmlParser xml_parser(std::uint8_t* image) {
    return {reinterpret_cast<decltype(XmlParser::load)>(image + 0xac5050),
            reinterpret_cast<Construct>(image + 0xac6820),
            reinterpret_cast<Construct>(image + 0x18d0),
            reinterpret_cast<decltype(XmlParser::attribute)>(image + 0xac8ae0),
            reinterpret_cast<decltype(XmlParser::child)>(image + 0xac8b20),
            reinterpret_cast<decltype(XmlParser::hash)>(image + 0xaa4680),
            reinterpret_cast<decltype(XmlParser::attribute_text)>(image + 0xacac10)};
}
std::array<const char*, 429> variable_names(std::uint8_t* image) {
    auto count = *reinterpret_cast<unsigned*>(image + 0x432af50);
    auto descriptors = *reinterpret_cast<const std::uint8_t**>(image + 0x432af58);
    if (count != 429 || !descriptors) throw std::runtime_error("unsupported native timecycle variables");
    std::array<const char*, 429> names{};
    for (std::size_t i = 0; i < names.size(); ++i) {
        names[i] = *reinterpret_cast<const char* const*>(descriptors + 32 * i + 8);
        if (!names[i] || !*names[i]) throw std::runtime_error("native timecycle variable has no name");
    }
    return names;
}
std::vector<std::string> datafile_paths(const std::uint8_t* manager, unsigned type) {
    if (type != 27 && type != 28 && type != 29 && type != 43 && type != 172)
        throw std::runtime_error("unsupported live datafile type");
    if (!manager) throw std::runtime_error("native datafile manager is not initialized");
    auto records = *reinterpret_cast<const std::uint8_t* const*>(manager);
    auto count = *reinterpret_cast<const std::uint16_t*>(manager + 8);
    auto capacity = *reinterpret_cast<const std::uint16_t*>(manager + 10);
    if (count > capacity || (count && !records)) throw std::runtime_error("invalid native datafile array");
    std::vector<std::string> result;
    for (std::size_t step = 0; step < count; ++step) {
        auto i = type == 172 ? count - step - 1 : step;
        auto record = records + 168 * i;
        if (*reinterpret_cast<const unsigned*>(record + 144) != type) continue;
        auto index = *reinterpret_cast<const int*>(record + 148);
        if (index == -1) break;
        if (index < 0 || static_cast<std::size_t>(index) != i)
            throw std::runtime_error("native datafile order changed");
        auto begin = reinterpret_cast<const char*>(record), end = std::find(begin, begin + 144, '\0');
        if (begin == end || end == begin + 144) throw std::runtime_error("invalid native datafile path");
        result.push_back(normalize_hook_path(std::string(begin, end)));
        if (type == 43) break;
    }
    return result;
}
}  // namespace
NativeSettings::NativeSettings(std::uint8_t* image) : image_(image) {
    if (!image) throw std::runtime_error("native settings require a verified game image");
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0xac6450, 183, "2642dcc398cd315bef85512853870be1d77904c15e4f59da871c71e960de6ac2"},
                    Guard{0xac68a0, 535, "8e94ea46fb6d8c83e3a2fe3c5d48d5b4b6659416e07c0ddf2c7a267d3e6fbff7"},
                    Guard{0xac5050, 569, "66421c9f527ff2398ffd4dd045b18ba2cdc180b34c65f2df7697d7574672aa27"},
                    Guard{0x10dcd0, 398, "98f07ff878250ce5af700f993008dba342a87b67c37d502980faee29226252ce"},
                    Guard{0x10e200, 87, "88434a86597d2af95cbdc39afe9e81d2bc094ae21ead6a576abd7097ffc5f1c7"},
                    Guard{0x34bc80, 31, "b296f235bd792181f0cf99e7cacf5a7b1fb04b33bb0986b5f254e45024f0b3ca"},
                    Guard{0x34bd70, 40, "392883c201b35092b6a8a71aa99e9bc595ce62819ee3adb1862cef9fd962c956"},
                    Guard{0x351420, 7, "f73959dfd451659ed5d9b330b767ad2478905751783d7996ae5a92d46306bcac"},
                    Guard{0x34bbc0, 119, "65981347f286e8070789c0026338b94967b6b4e208622c8ca6f49a751016b13d"},
                    Guard{0x34bcb0, 119, "5c5e93e70e9929fcb0d8d6602e37634dbba55d88a714b830f4320c5b3f0d3c14"},
                    Guard{0x351380, 119, "876782fb45b2d11ee088422347d10b1e279ea16f1603550439940bcb6494a012"},
                    Guard{0xb5ea20, 150, "b35e4772643b16f0751473b227b96a3554ec6946f798adf7ca650939547a211c"},
                    Guard{0xb5eb20, 76, "256d248edc09c03873be85e8215f3b9202e960c95eaeb5f1306c6455215ac50c"},
                    Guard{0xb5eb70, 22, "44237438ee906763d77b6dbccb123979793d1e874282fa6b40d0eae0994a37d7"},
                    Guard{0xb9c7d0, 313, "5bb54946512e330927625fbcdfd756e38382fb5c6626802b0a2a4b264156d2ac"},
                    Guard{0xb9c9c0, 141, "e73df9c904234aebb7e987c110bc44a811a382434a443dcfa0a3a7e591c26ba3"},
                    Guard{0xb9ca50, 514, "f86a7304ec91c9d066201d0229074939f95bea238a71a122f9d6f235fa4bb2e7"},
                    Guard{0x1f5d3c0, 63, "d85b2d46f242c9a05548f6520a5fdd2c116288a4c1f1e1c54456bf4a7ec2f5d9"},
                    Guard{0x148b80, 12, "74c839d99c9e17fa792e04edd2bec4e2adff4ac99438a9e258196fb0f5ecb308"},
                    Guard{0xbbdb40, 206, "6c4003f874f25268a02b17c93d0e8160fdc200f34dae23caad7a2458e448b29d"},
                    Guard{0xd20f80, 41, "7516f52fa8fef4fe56aa0a9358b196c231c4b834ee47d86578942a054c273145"},
                    Guard{0xc60f40, 119, "87988003f572b7db493dce2e462b9964c2610008a4d5b4038e83a97cad147e6f"},
                    Guard{0xc60ff0, 150, "2267b73b3510731630c9316cbdf77c6513d2c0d3d1e736dc50176dbe9858b6c7"},
                    Guard{0xc61110, 110, "2fcf2a58d6eb0ab4f34df8606b15eaa3efbeba380db3370e29fd7b7191c814d4"},
                    Guard{0xc61180, 158, "a2710cc38dac006d21fbc22aa5079d80dac13f343f49784995d9eef1fb4bf1f0"},
                    Guard{0x315a0, 7, "92eb3b367d6ee91190fb0a8be2e0959e6ee590dca281c332dfc805ffe6f846d2"},
                    Guard{0xac8ae0, 9, "0bc837bcf242795bcc4f7651d7ec50b2146679c1ce8a56c9ba0f495835c767c5"},
                    Guard{0xacac10, 364, "677f1475c9ecd80eeb54f0393608b0e76c3d2af29ff7104229b29acda758248c"},
                    Guard{0xac8b20, 111, "96d4e299b69411ca7275cc88c89e2ef253349b8b3dc12fdfa353880ec815c84f"},
                    Guard{0xac6820, 126, "0fc3dc4dc393d79ca14d04ec8f23b05db197d666ed201fce4b82e41e2fe9e3f5"},
                    Guard{0xaa4680, 25, "65839c70bb05a9b7d32f8d8d75d1947c65525bcf5adb069c8852f3dc1d6fe3ac"},
                    Guard{0x18d0, 97, "86d77611b619e083e10e2e4f04ddc8ca4bf815175f27969a82fd5998a2c0dae9"},
                    Guard{0xcf41d0, 683, "0c8e91147738029b1a0b966c9a077d39757b8ac0cd5cd38bf758c655970d7f70"},
                    Guard{0xcf4480, 617, "1fba1f203fa7257aa612b83a2625de28182483a415bea3f201ed4562ce69dc4a"},
                    Guard{0x118f00, 330, "8b4d23d2a0c85b1ca687a770211ce426c88d57d2e4faba5ae9132729df222669"},
                    Guard{0x1012c0, 210, "2f5788e156ea3c9794756a6981c6772ce92daad3e24fdfa4ebd7d5b0f87c3647"},
                    Guard{0x1014c0, 135, "883c5cd7879ff77251b70e22bb3ecfd5813cfc2a943d0b6d83e66226eb21635e"},
                    Guard{0x104280, 52, "dec9b493d886143ddea65f9570799c67e9b57a22d69c2abe3389a8a7c2ecb4e1"},
                    Guard{0x1049c0, 85, "73c01830d2415b48ef4385b87cf5af843ecb6a37e9784d36ccb36a92a09f7946"},
                    Guard{0x104ca0, 1391, "b3d8d7916cc7ad00daa3b290f37ae3c0ac2ef84132b6da7ca4ea7937582fcbd6"},
                    Guard{0x105850, 155, "8f23aa444fb100c9c43d798a8b161cbb16814633986349261eadbf0992d62f19"},
                    Guard{0x1044eb0, 75, "c3fe42f9b67ae75f55d22b75a9f82ead1940c234c44c0dc89c634cdb2da8971d"},
                    Guard{0xb95450, 790, "2d875351f4afbe8c5df07769dace64ff6d6384cb22ce9e4173484cdbefb7f6ed"},
                    Guard{0x12b8bf0, 1037, "4bfcdb1578a61e78c710aa1c12f11ecd59bf4131e49aa5e13b92af5073cba920"},
                    Guard{0x1c25160, 1934, "de04b4eac9e318b8525c65362feb95c1313754306c82494a2e1bf23aaa1caaf5"},
                    Guard{0x11a530, 139, "cf19c8d080a93fda1f03bb20d9dde3cd4a141c9c7493f86a0d46372cef16ca31"},
                    Guard{0xaa3e60, 15, "6d0106c719091cf1264ff6ff6dcd6e48230712bf2abecd6bb47cc309c099a59a"},
                    Guard{0x18b0, 18, "f4878e2e3fb82d6fa2036d0bee9c719be53cecf15a90a4e04b1ccf867349b6e3"},
                    Guard{0xbc2f70, 653, "57888390360690688ead4980b292c3ca5375d4e523da25c6662f574730e09bf9"},
                    Guard{0xf7d70, 8, "7a875ff9c97c9c035ed00be150aac11530b1edbdf9a3a42338dc6d5630b6cccf"},
                    Guard{0xcf7d90, 119, "a7fcb30f203d4d32db8e7b40b4f899c982205a01c9dc54efdf4b512db85e7fe1"},
                    Guard{0xcf7e10, 801, "9459eb8d919277d614e860230d537c6c3a3d077499defeba05e57dd5d9dfd05c"},
                    Guard{0xcf8140, 133, "972bdc31454e7bd283f18d4a677ad22725581ecc2ca8c5612903f9ec9a1db835"},
                    Guard{0xcf70d0, 347, "512b686489b4047cb924cf3df94268f6b450d77bacbb82713a6ad1007ad689c6"},
                    Guard{0xcf6c20, 1072, "ff39a54bb969a0479bfbe35bd543f78059e32b5a7f9823ffe6831694388675e4"},
                    Guard{0xcf7230, 132, "c4532c225157c52579a1d18ce650e99cbd4630a88093d9e83cb9c063819c33d3"},
                    Guard{0x1388f0, 14, "e3b40d5d969e7632142454ccee1e0bb3c8bc529a19475beff0183b5d47d29af4"},
                    Guard{0x138920, 14, "c572addf33ff7aa58dc9f7db881040a6ff8a32a80f03c8aeea9fc40bf36e25e7"},
                    Guard{0x1c258f0, 213, "629a0adcaf783bee7dc3b0286a5fa030b222955f8f097d39f54c19d60073c007"},
                    Guard{0x12cf3f0, 846, "c426383c4f22782dc129f165391e7c938846e6ecdfcee84337d3fe16e82b2409"},
                    Guard{0xcf7570, 234, "537bad0cda0f57effc003c628235684fbf21fb6cce9cac1821a18817368e9098"},
                    Guard{0x12a7020, 46, "ae370435ccd4392a585f7c473acddf521155ae3f5aa5929baf569d0b9914bded"},
                    Guard{0x12cf100, 195, "2573d826799f5f9103ebb128ff4b51b739f17b7917e07d8dc1d15ac36f1b90ab"},
                    Guard{0x136d060, 296, "fdc19aa67364926bd0bba6f8019e2ab661a47a3e3cefaafb0dfc6d7ca740b0af"},
                    Guard{0x136d190, 186, "c35d3fdf5e8d99fbbe37ee9de643d69acfeeb783c1efb90a5de00e4a38d63d0e"},
                    Guard{0x12cfc10, 630, "4fb2ce6fe3e7f727e5b77473f800af5a60e1ed9335f9db64c96c91eb91ebfedd"},
                    Guard{0xb39480, 56, "0fd1ef92409ef47431d7c49cb491e9be4a954a9de80a4907046bcb94427d4c72"},
                    Guard{0x12cf750, 1206, "c1ca4ec85392d3891619aea88e5b3409ddf0ce1dac4e4b3153fba79b53d69b05"},
                    Guard{0x12cefe0, 212, "94acfc831f55e0b614cecb893710a09971a1817e2e6dfbbbee91dc85993d1cd1"},
                    Guard{0x1f4bc80, 119, "9e062ef9761489e25c3b602bee16f4e47079a5881e7a728bfbbb806f3e8533c3"},
                    Guard{0x1f4bd80, 100, "7f4e9a4d94f1162c88873e74e92541cecd2f30b5d2c5f333cbf4377b149ab5d1"},
                    Guard{0x1f4bdf0, 119, "fc2c1fb04c5e5ce2370b2372c6260ffe270ce0a61fc2c740b972b1ba41ca3acf"},
                    Guard{0x1f4bf50, 196, "1b7a82dfc425d40dc6ebf69bd138a2c5bad9b6a4ca6a434e8d1c7036b0562291"},
                    Guard{0xb36cd0, 1945, "d3cb374bcac636b550d2786302c67f723f7fd38f09a01934a72196adcfde7dba"},
                    Guard{0xb2e520, 60, "79f91898b102b2a74b63d90a94b85e6854a7fd5435ba9bfc32e6b8d7c2b63157"},
                    Guard{0xb280a0, 241, "9d87a830e4b14de975051d84c972f1618bbc4af781293dde82e01e0bdf15fcc2"},
                    Guard{0xb2cc30, 200, "79b89267f116d489a35b4aac3b97a7ac628510d030e91fd5f9dc03b3b32938a1"},
                    Guard{0xbbde40, 229, "bc3db4fa768958471b84f045eaa21f3f6c557add64343fd14b0e1731e1c594cd"},
                    Guard{0xb2eb80, 219, "26aab2aa643f232b0f6cdbe79f641e4d02683cca58010884ee073a1bfaab6cfc"},
                    Guard{0xbbdf30, 2419, "8946093063fd7a555aa7c78bcf2ded1844125c3fb58f7f5b2ae682b92830b949"},
                    Guard{0xb2d880, 1646, "4436fa234942227d5a29fcc357d67d759979fe7c1985ddf3b33cf6b7899e1283"},
                    Guard{0x1f5d440, 791, "65c1c8c89bfb1d7a12be03f8d381b590689930d8f70d0714a5e8b0a5c2e1b080"},
                    Guard{0x1f5d780, 216, "d61d23cfe069fcd739a2f206a1bcd4f95604f1f7f1f8662ae5cc8dcb05f22ec5"},
                    Guard{0xb2d430, 611, "4ed5318326e285750584bae4d22ca0b2bea5f3717bd4c9fb7798ec4402f344e9"},
                    Guard{0xb28ca0, 150, "d654689b0de0cfe059dd7710c38064780100ef9ef4a86aed60267ad5df5e3fad"},
                    Guard{0xb28d60, 5, "84010a2191dbc0c1bdc6ab1bff116cf0c5c73548366be79a9e833c9e6586cf56"},
                    Guard{0xb2b510, 1659, "1d48ef71aa897846625dddd5ffa92692af8260a72ea7405c0296bfb4b9c39511"},
                    Guard{0xbbd6e0, 116, "acb748b8b147ee228f9ce0089c2308332ee47767759a0aa2e8a8735304e35b64"},
                    Guard{0xb289f0, 150, "730c4b7f5afe13576d2f7f3e63c2e12d85f6de0f9fc7b6fa062a9d7efa26ff7e"},
                    Guard{0xb28ba0, 241, "f0056f3be9d4e5fe1f0fe4fd238e05c33ed6ebc6275fb0408e80f1ba620e207e"},
                    Guard{0xbbd600, 132, "ab47118707823756225736b8ebbfe145bd57db68c04a04c5f9329cd8a05dd339"},
                    Guard{0xb288a0, 119, "74722404bc209fb5dc8d7ef459e5af88073b44cd4b1dfd79f9d1db2012634cfc"},
                    Guard{0xb28990, 83, "489fd0708c916e3d50c201b8b72dabe3d7dce469703543cf54abc1552b34d547"},
                    Guard{0xb28d80, 266, "8d8681c7ea7247caf3520c200f81f93fc0eef5fb3b22e6a2c69ab95a7ea4603e"},
                    Guard{0xbbd6a0, 48, "02bf7a7e43889fb565c3a874a1f6e72692ba28a7c99bddc234ab36b6e587b8e8"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error(std::format("unsupported native settings function RVA {:x}", guard.rva));
}
void* NativeSettings::parser() const {
    auto manager = *reinterpret_cast<std::uint8_t**>(image_ + 0x4152170);
    if (!manager) throw std::runtime_error("native XML parser is not initialized");
    auto& pending = *reinterpret_cast<std::int32_t*>(manager + 176);
    if (std::atomic_ref(pending).load(std::memory_order_acquire) != 0)
        throw std::runtime_error("native asynchronous XML loads are still pending");
    return manager;
}
std::optional<NativeScalarChange> NativeSettings::stage_scalar(std::string_view input, const Bytes& xml) const {
    auto path = normalize_hook_path(input);
    if (path == "common:/data/playerswitch.meta")
        return stage_player_switch(image_ + 0x42e2bf0, parser(), *reinterpret_cast<void**>(image_ + 0x42ea440), xml,
                                   reinterpret_cast<Construct>(image_ + 0xc61110),
                                   reinterpret_cast<Construct>(image_ + 0xc61180),
                                   reinterpret_cast<ParseObject>(image_ + 0xac68a0));
    std::size_t object, descriptor, size, constructor;
    const std::uint32_t* water_region = nullptr;
    std::uint32_t expected_region = 0;
    if (path == "common:/data/cpqsmix_ssaosettings.xml") {
        object = 0x2fa5f80;
        descriptor = 0x2fa64c8;
        size = 28;
        constructor = 0x34bc80;
    } else if (path == "common:/data/hbaosettings.xml") {
        object = 0x2fa61a0;
        descriptor = 0x2fa6500;
        size = 52;
        constructor = 0x34bd70;
    } else if (path == "common:/data/watertune.xml" || path == "common:/data/watertune_heistisland.xml") {
        water_region = reinterpret_cast<const std::uint32_t*>(image_ + 0x2fa6d7c);
        auto region = *water_region;
        expected_region = region;
        if (region > 1) throw std::runtime_error("unsupported active water region");
        if ((path == "common:/data/watertune_heistisland.xml") != (region == 1)) return std::nullopt;
        object = 0x2fa6a24;
        descriptor = 0x2fa6cd0;
        size = 80;
        constructor = 0x351420;
    } else
        throw std::runtime_error("no scalar settings handler for " + path);
    auto change =
        sandloader::stage_scalar(image_ + object, size, parser(), *reinterpret_cast<void**>(image_ + descriptor), xml,
                                 reinterpret_cast<Construct>(image_ + constructor),
                                 water_region ? reinterpret_cast<Initialize>(image_ + 0xac6450) : nullptr,
                                 reinterpret_cast<ParseObject>(image_ + 0xac68a0));
    change.water_region = water_region;
    change.expected_region = expected_region;
    return change;
}
std::unique_ptr<NativeOwnedChange> NativeSettings::stage_owned(std::string_view input, const Bytes& xml) const {
    auto path = normalize_hook_path(input);
    std::size_t object, descriptor, size, constructor, destructor;
    if (path == "common:/data/lensflare_m.xml" || path == "common:/data/lensflare_f.xml" ||
        path == "common:/data/lensflare_t.xml") {
        object = path == "common:/data/lensflare_m.xml"   ? 0x415ed60
                 : path == "common:/data/lensflare_f.xml" ? 0x415edb8
                                                          : 0x415ee10;
        descriptor = 0x42dcb88;
        size = 88;
        constructor = 0xb5eb20;
        destructor = 0xb5eb70;
    } else if (path == "common:/data/effects/vfxlightningsettings.xml") {
        object = 0x42e0208;
        descriptor = 0x42e0858;
        size = 952;
        constructor = 0xb9c9c0;
        destructor = 0x148b80;
        if (*reinterpret_cast<void**>(image_ + object) != image_ + 0x2623770)
            throw std::runtime_error("native lightning settings type is not initialized");
    } else
        throw std::runtime_error("no allocated settings handler for " + path);
    return sandloader::stage_owned(image_ + object, size, parser(), *reinterpret_cast<void**>(image_ + descriptor), xml,
                                   reinterpret_cast<Construct>(image_ + constructor),
                                   reinterpret_cast<Construct>(image_ + destructor),
                                   reinterpret_cast<ParseObject>(image_ + 0xac68a0));
}
std::vector<std::string> NativeSettings::timecycle_paths() const {
    auto count = *reinterpret_cast<std::uint16_t*>(image_ + 0x432af68);
    auto paths = *reinterpret_cast<const char**>(image_ + 0x432af60);
    if (!paths || !count || count > 32) throw std::runtime_error("native timecycles are not initialized");
    std::vector<std::string> result;
    for (unsigned i = 0; i < count; ++i) {
        auto begin = paths + 64 * i, end = std::find(begin, begin + 64, '\0');
        if (begin == end || end == begin + 64) throw std::runtime_error("invalid native timecycle filename");
        auto path = normalize_hook_path(std::string(begin, end));
        if (!path.ends_with(".xml")) path += ".xml";
        result.push_back(std::move(path));
    }
    return result;
}
NativeScalarChange NativeSettings::stage_timecycle(std::size_t index, const Bytes& xml) const {
    auto manager = parser();
    auto count = *reinterpret_cast<std::uint16_t*>(image_ + 0x432af68);
    auto regions = *reinterpret_cast<std::uint16_t*>(image_ + 0x432af78);
    auto region_hashes = *reinterpret_cast<const std::uint32_t**>(image_ + 0x432af70);
    auto samples = *reinterpret_cast<std::uint16_t*>(image_ + 0x432af88);
    auto variables = *reinterpret_cast<unsigned*>(image_ + 0x432af50);
    auto defaults = *reinterpret_cast<const std::uint8_t**>(image_ + 0x432af58);
    auto cycles = *reinterpret_cast<std::uint8_t**>(image_ + 0x4819fe8);
    if (!cycles || !count || count > 32 || index >= count || !defaults || variables != 429 || !region_hashes ||
        !regions || regions > 2 || !samples || samples > 13)
        throw std::runtime_error("unsupported native timecycle dimensions");
    auto names = variable_names(image_);
    return sandloader::stage_timecycle(cycles + 22496 * index, manager, xml, {region_hashes, regions}, names,
                                       xml_parser(image_),
                                       reinterpret_cast<void (*)(void*, const char*)>(image_ + 0xcf41d0));
}
std::vector<std::string> NativeSettings::datafile_paths(unsigned type) const {
    return sandloader::datafile_paths(*reinterpret_cast<const std::uint8_t**>(image_ + 0x29cafc0), type);
}
NativeScalarChange NativeSettings::stage_fire(std::span<const Bytes> files) const {
    if (*reinterpret_cast<void**>(image_ + 0x2488b30 + 16) != image_ + 0x104ca0)
        throw std::runtime_error("unsupported native fire tokenizer");
    return sandloader::stage_fire(image_ + 0x4171540, files,
                                  {image_ + 0x2bc3fe0, image_ + 0x2488b30,
                                   reinterpret_cast<decltype(FireParser::open)>(image_ + 0x1012c0),
                                   reinterpret_cast<Construct>(image_ + 0x1014c0),
                                   reinterpret_cast<decltype(FireParser::initialize)>(image_ + 0x104280),
                                   reinterpret_cast<decltype(FireParser::number)>(image_ + 0x1049c0),
                                   reinterpret_cast<decltype(FireParser::token)>(image_ + 0x104ca0),
                                   reinterpret_cast<Construct>(image_ + 0x105850),
                                   reinterpret_cast<decltype(FireParser::group)>(image_ + 0x1044eb0),
                                   reinterpret_cast<decltype(FireParser::hash)>(image_ + 0xaa4680)});
}
std::vector<NativeScalarChange> NativeSettings::stage_time(const Bytes& xml) const {
    auto count = *reinterpret_cast<std::uint32_t*>(image_ + 0x4712790);
    auto samples = *reinterpret_cast<std::uint16_t*>(image_ + 0x432af88);
    auto regions = *reinterpret_cast<std::uint16_t*>(image_ + 0x432af78);
    auto region_hashes = *reinterpret_cast<const std::uint32_t**>(image_ + 0x432af70);
    auto timing = *reinterpret_cast<CycleSample**>(image_ + 0x432af80);
    if (!timing || !count || count != samples || count > 13 || !regions || regions > 2 || !region_hashes ||
        *reinterpret_cast<std::uint32_t*>(image_ + 0x481c760) != regions ||
        !std::equal(region_hashes, region_hashes + regions, reinterpret_cast<const std::uint32_t*>(image_ + 0x481c768)))
        throw std::runtime_error("clock and timecycle layouts are inconsistent");
    return sandloader::stage_time(
        {reinterpret_cast<std::int32_t*>(image_ + 0x471278c),
         {reinterpret_cast<ClockSample*>(image_ + 0x47127a0), count},
         {timing, samples},
         {region_hashes, regions},
         {reinterpret_cast<float*>(image_ + 0x481c3e4), reinterpret_cast<float*>(image_ + 0x481c3e8),
          reinterpret_cast<float*>(image_ + 0x481c3ec), reinterpret_cast<float*>(image_ + 0x481c3f8),
          reinterpret_cast<float*>(image_ + 0x481c3fc), reinterpret_cast<float*>(image_ + 0x481c400)}},
        parser(), xml, xml_parser(image_));
}
std::unique_ptr<NativeModifierChange> NativeSettings::stage_modifiers(std::span<const Bytes> current_files,
                                                                      std::span<const Bytes> next_files) const {
    auto manager = parser();
    auto names = variable_names(image_);
    auto xml = xml_parser(image_);
    auto current = parse_modifiers(manager, current_files, names, xml);
    auto next = parse_modifiers(manager, next_files, names, xml);
    ModifierFunctions functions{reinterpret_cast<decltype(ModifierFunctions::allocate)>(image_ + 0x18b0),
                                reinterpret_cast<decltype(ModifierFunctions::release)>(image_ + 0x18d0),
                                reinterpret_cast<decltype(ModifierFunctions::lock)>(image_ + 0x1388f0),
                                reinterpret_cast<decltype(ModifierFunctions::unlock)>(image_ + 0x138920),
                                reinterpret_cast<decltype(ModifierFunctions::sort)>(image_ + 0xbc2f70),
                                reinterpret_cast<ModifierFunctions::Less>(image_ + 0xf7d70),
                                reinterpret_cast<decltype(ModifierFunctions::find_index)>(image_ + 0xcf7570)};
    auto types = *reinterpret_cast<std::uint8_t**>(image_ + 0x432af28);
    auto count = *reinterpret_cast<std::uint16_t*>(image_ + 0x432af30);
    auto capacity = *reinterpret_cast<std::uint16_t*>(image_ + 0x432af32);
    if (count > capacity || (count && !types)) throw std::runtime_error("invalid native ambient type array");
    return std::make_unique<NativeModifierChange>(image_ + 0x4819f80, image_ + 0x432afb0, image_ + 0x432b070, functions,
                                                  current, next,
                                                  std::span<std::uint8_t>{types, 64 * static_cast<std::size_t>(count)});
}
std::vector<NativeScalarChange>
NativeSettings::stage_weather(std::span<const Bytes> current_files, std::span<const Bytes> next_files,
                              const std::function<Bytes(std::string_view, bool)>& read_particle) const {
    if (!read_particle) throw std::runtime_error("weather staging requires a particle file resolver");
    auto manager = parser();
    auto particles = [&](std::uint8_t* slot, std::string_view emitter, std::string_view render,
                         std::vector<NativeScalarChange>& changes) {
        for (bool is_render : {false, true}) {
            auto path = normalize_hook_path(is_render ? render : emitter);
            if (path.empty()) throw std::runtime_error("weather particle filename is empty");
            if (!path.ends_with(".xml")) path += ".xml";
            auto current = read_particle(path, false), next = read_particle(path, true);
            if (current == next) continue;
            changes.push_back(
                stage_particle(slot + (is_render ? 128 : 16), is_render ? 224 : 112, manager,
                               *reinterpret_cast<void**>(image_ + (is_render ? 0x4f177e8 : 0x4f177b0)), current, next,
                               reinterpret_cast<Construct>(image_ + (is_render ? 0x1f4bf50 : 0x1f4bd80)),
                               reinterpret_cast<ParseObject>(image_ + 0xac68a0),
                               reinterpret_cast<std::uintptr_t>(image_ + (is_render ? 0x2623a30 : 0x271f300))));
        }
    };
    return sandloader::stage_weather(image_ + 0x4710ad8, {image_ + 0x4153810, image_ + 0x4154b30, image_ + 0x4155e50},
                                     manager, *reinterpret_cast<void**>(image_ + 0x47167d8), current_files, next_files,
                                     {reinterpret_cast<Construct>(image_ + 0x12a7020),
                                      reinterpret_cast<Construct>(image_ + 0x12cf100),
                                      reinterpret_cast<ParseObject>(image_ + 0xac68a0),
                                      reinterpret_cast<decltype(WeatherFunctions::type)>(image_ + 0x12cfc10),
                                      reinterpret_cast<decltype(WeatherFunctions::hash)>(image_ + 0xaa4680)},
                                     particles);
}
NativeScalarChange NativeSettings::stage_weather_duration() const {
    return sandloader::stage_weather_duration(image_ + 0x4710ad8);
}
std::unique_ptr<NativeOwnedChange> NativeSettings::stage_cloud_keyframes(const Bytes& current,
                                                                         const Bytes& next) const {
    auto manager = parser();
    auto hats = *reinterpret_cast<const std::uint8_t**>(image_ + 0x42d5a48);
    if (!hats || *reinterpret_cast<const void* const*>(image_ + 0x42d5888) != image_ + 0x26237f0)
        throw std::runtime_error("native cloud managers are not initialized");
    auto count = *reinterpret_cast<const std::uint16_t*>(hats + 48);
    return sandloader::stage_cloud_keyframes(
        image_ + 0x42d5888, count, manager, current, next, xml_parser(image_),
        {reinterpret_cast<Construct>(image_ + 0xb2e520),
         reinterpret_cast<Construct>(image_ + 0xb280a0),
         reinterpret_cast<Construct>(image_ + 0xb2cc30),
         reinterpret_cast<Construct>(image_ + 0xbbde40),
         reinterpret_cast<decltype(CloudMapFunctions::allocate)>(image_ + 0x18b0),
         reinterpret_cast<decltype(CloudMapFunctions::insert)>(image_ + 0xb2eb80),
         {reinterpret_cast<Construct>(image_ + 0x1f5d3c0), reinterpret_cast<Construct>(image_ + 0xd20f80),
          reinterpret_cast<decltype(CloudCurveFunctions::add)>(image_ + 0x1f5d440),
          reinterpret_cast<decltype(CloudCurveFunctions::copy)>(image_ + 0x1f5d780)}});
}
std::unique_ptr<NativeOwnedChange> NativeSettings::stage_cloud_hats(const Bytes& current, const Bytes& next) const {
    auto target = *reinterpret_cast<std::uint8_t**>(image_ + 0x42d5a48);
    if (!target || *reinterpret_cast<void**>(target) != image_ + 0x2622f70)
        throw std::runtime_error("native cloud hat manager type is not initialized");
    return sandloader::stage_cloud_hats(target, parser(), *reinterpret_cast<void**>(image_ + 0x42d5968), current, next,
                                        reinterpret_cast<Construct>(image_ + 0xb28d60),
                                        reinterpret_cast<Construct>(image_ + 0x148b80),
                                        reinterpret_cast<ParseObject>(image_ + 0xac68a0));
}
bool NativeSettings::cloud_hats_idle() const {
    return sandloader::cloud_hats_idle(*reinterpret_cast<void**>(image_ + 0x42d5a48));
}
}  // namespace sandloader
