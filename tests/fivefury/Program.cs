using FiveFury.Rpf;
using System.Text;
using FiveFury.Cryptography;
using System.Security.Cryptography;
using System.IO.Compression;
using System.Buffers.Binary;

if (args is ["--native-rpf", string plainPath, string encodedPath, string nativeGameRoot])
{
    using var crypto = DiscoverCrypto(nativeGameRoot);
    using var plain = RpfReadSession.Open(plainPath);
    using var encoded = RpfReadSession.Open(encodedPath, crypto);
    var files = plain.Archive.EnumerateEntries().OfType<RpfFileEntry>().ToArray();
    var actual = encoded.Archive.EnumerateEntries().OfType<RpfFileEntry>().ToDictionary(e => e.Path);
    if (files.Length != actual.Count) throw new InvalidDataException("Native snapshot file count differs.");
    foreach (var file in files) Equal(file.ReadLogical(), actual[file.Path].ReadLogical());
    Console.WriteLine($"FiveFury.NET verified the NG snapshot under its physical filename and all {files.Length} file payloads.");
    return;
}

if (args is ["--map-roundtrip", string mapArchive, string mapOriginal])
{
    using var session = RpfReadSession.Open(mapArchive);
    var entry = session.Archive.Find("new.ymap") as RpfResourceFileEntry
        ?? throw new InvalidDataException("Patched YMAP was not stored as a resource.");
    byte[] bytes = entry.ReadStandalone(16 * 1024 * 1024);
    Equal(File.ReadAllBytes(mapOriginal), bytes);
    var map = FiveFury.Ymap.Ymap.Read(bytes);
    Console.WriteLine($"FiveFury.NET read all {map.Entities.Count} YMAP entities from the patched RPF; standalone bytes match the stock sample exactly.");
    return;
}

if (args is ["--map-sample", string mapGame, string mapOutput])
{
    using var crypto = DiscoverCrypto(mapGame);
    foreach (string outer in new[] { "update/update.rpf", "x64m.rpf" })
    {
        using var session = RpfReadSession.Open(Path.Combine(mapGame, outer), crypto);
        var archives = new Queue<(RpfArchive Archive, string Path, int Depth)>();
        archives.Enqueue((session.Archive, outer, 0));
        for (int inspected = 0; archives.Count > 0 && inspected < 32; ++inspected)
        {
            var current = archives.Dequeue();
            var entries = current.Archive.EnumerateEntries().OfType<RpfFileEntry>().ToArray();
            var entry = entries.OfType<RpfResourceFileEntry>().FirstOrDefault(e => e.Name.EndsWith(".ymap", StringComparison.OrdinalIgnoreCase));
            if (entry is not null)
            {
                byte[] bytes = entry.ReadStandalone(16 * 1024 * 1024);
                var map = FiveFury.Ymap.Ymap.Read(bytes);
                uint version = BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(4, 4));
                Directory.CreateDirectory(mapOutput);
                File.WriteAllBytes(Path.Combine(mapOutput, "sample.ymap"), bytes);
                var evidence = new { source = current.Path + "/" + entry.Path, version,
                    name = map.Name.Value, parent = map.Parent.Value, entities = map.Entities.Count,
                    sha256 = Convert.ToHexString(SHA256.HashData(bytes)) };
                string json = System.Text.Json.JsonSerializer.Serialize(evidence);
                File.WriteAllText(Path.Combine(mapOutput, "sample.json"), json);
                Console.WriteLine(json);
                return;
            }
            if (current.Depth == 4) continue;
            foreach (var nested in entries.OfType<RpfBinaryFileEntry>()
                .Where(e => e.Name.EndsWith(".rpf", StringComparison.OrdinalIgnoreCase))
                .OrderByDescending(e => e.Name.Contains("metadata", StringComparison.OrdinalIgnoreCase)).Take(32))
                archives.Enqueue((session.OpenNested(nested), current.Path + "/" + nested.Path, current.Depth + 1));
        }
    }
    throw new InvalidDataException("No resource YMAP found within the bounded stock archive search.");
}

if (args is ["--cloud-inventory", string cloudFixture, string cloudGame])
{
    using var crypto = DiscoverCrypto(cloudGame);
    var inventories = new Dictionary<string, string[]>();
    var contents = new Dictionary<string, Dictionary<string, string>>();
    foreach (string state in new[] { "on", "off" })
    {
        string folder = Path.Combine(cloudFixture, $"installed-{state}", "cloud-files");
        using var session = RpfReadSession.Open(Path.Combine(folder, "v_clouds.rpf"), crypto);
        string[] names = session.Archive.EnumerateEntries().OfType<RpfFileEntry>().Select(e => e.Path).Order().ToArray();
        inventories.Add(state, names);
        contents.Add(state, session.Archive.EnumerateEntries().OfType<RpfResourceFileEntry>()
            .ToDictionary(e => e.Path, e => Convert.ToHexString(SHA256.HashData(e.ReadLogical()))));
        var catalog = FiveFury.Ytyp.Ytyp.Read(((RpfResourceFileEntry)session.Archive.Find("v_clouds.ytyp")!).ReadStandalone());
        var definitions = catalog.Archetypes.Select(a => a is FiveFury.Ytyp.BaseArchetypeDef d ? new {
            type = a.GetType().Name, name = d.Name.Value, flags = (uint)d.Flags, special = (uint)d.SpecialAttribute,
            lod = d.LodDistance, hd_texture_distance = d.HdTextureDistance, bounds = d.Bounds, sphere = d.BoundingSphere,
            texture = d.TextureDictionary.Value, clip = d.ClipDictionary.Value, drawable = d.DrawableDictionary.Value,
            physics = d.PhysicsDictionary.Value, asset_type = (int)d.AssetType, asset = d.AssetName.Value,
            extensions = d.Extensions.Count, padding0 = d.Padding0, padding1 = d.Padding1
        } : throw new InvalidDataException($"Unsupported cloud archetype: {a.GetType().Name}")).ToArray();
        File.WriteAllText(Path.Combine(cloudFixture, $"cloud-archetypes-{state}.json"), System.Text.Json.JsonSerializer.Serialize(new {
            name = catalog.Name.Value, definitions, extensions = catalog.Extensions.Count,
            composites = catalog.CompositeEntityTypes.Count, dependencies = catalog.Dependencies.Select(h => h.Value),
            diagnostics = catalog.Validate(FiveFury.GameTarget.Enhanced).Diagnostics
        }, new System.Text.Json.JsonSerializerOptions { IncludeFields = true }));
        var cloudXml = System.Xml.Linq.XDocument.Load(Path.Combine(folder, "clouds.xml"));
        var resources = names.Select(Path.GetFileNameWithoutExtension).ToHashSet(StringComparer.OrdinalIgnoreCase);
        foreach (var layer in cloudXml.Descendants("mFilename"))
            if (!resources.Contains(layer.Value)) throw new InvalidDataException($"Missing {state} cloud layer: {layer.Value}");
        Console.WriteLine($"Cloud {state}: {names.Length} archive files; every XML layer has a resource.");
    }
    string output = Path.Combine(cloudFixture, "cloud-archive-entries.json");
    File.WriteAllText(output, System.Text.Json.JsonSerializer.Serialize(inventories));
    File.WriteAllText(Path.Combine(cloudFixture, "cloud-resource-hashes.json"), System.Text.Json.JsonSerializer.Serialize(contents));
    foreach (string name in contents["on"].Keys.Intersect(contents["off"].Keys))
        if (contents["on"][name] != contents["off"][name]) Console.WriteLine($"Changed resource: {name}");
    Console.WriteLine($"Added: {string.Join(", ", inventories["on"].Except(inventories["off"]))}");
    Console.WriteLine($"Removed: {string.Join(", ", inventories["off"].Except(inventories["on"]))}");
    Console.WriteLine(output);
    return;
}

if (args is ["--standalone-rpf", string snapshots])
{
    int verified = 0;
    foreach (string fixture in Directory.EnumerateDirectories(snapshots))
    {
        string archive = Path.Combine(fixture, "standalone.rpf");
        if (!File.Exists(archive)) continue;
        string keys = Path.Combine(fixture, "SandLoader.keys");
        byte[]? ng = File.Exists(Path.Combine(keys, "ng-decrypt.bin")) ? File.ReadAllBytes(Path.Combine(keys, "ng-decrypt.bin")) : null;
        using var crypto = new GameCrypto(File.ReadAllBytes(Path.Combine(keys, "aes.bin")), ng);
        using var stream = File.OpenRead(archive);
        using var session = RpfReadSession.Open(stream, "outer.rpf", crypto);
        var data = session.Archive;
        if (Path.GetFileName(fixture).EndsWith("-nested", StringComparison.Ordinal))
        {
            Equal([(byte)'S'], Binary(data, "sibling.bin").ReadLogical());
            data = session.OpenNested(Binary(data, "child.rpf"));
        }
        Equal([(byte)'K'], Binary(data, "keep.bin").ReadLogical());
        for (int i = 0; i < 24; ++i)
            Equal([(byte)'N'], Binary(data, $"new/path/added-long-file-{i}.bin").ReadLogical());
        ++verified;
    }
    if (verified != 6) throw new InvalidDataException($"Expected six OPEN/AES/NG snapshots; found {verified}.");
    Console.WriteLine("FiveFury.NET independently read all six standalone root/nested OPEN/AES/NG exports and their cache-only additions.");
    return;
}

if (args.Length is not (1 or 2 or 3))
    throw new ArgumentException("Pass the fixture directory printed by sandloader_core_tests.exe.");
string directory = args[0];
foreach ((string file, byte expected) in new[] { ("patched.rpf", (byte)'O'), ("fitting.rpf", (byte)'M') })
{
    using var stream = File.OpenRead(Path.Combine(directory, file));
    using var session = RpfReadSession.Open(stream, "outer.rpf");
    RpfArchive a = session.OpenNested(Binary(session.Archive, "a.rpf"));
    if (file == "patched.rpf")
        Equal(File.ReadAllBytes(Path.Combine(directory, "grown.bin")), Binary(a, "a.bin").ReadLogical());
    RpfArchive b = session.OpenNested(Binary(a, "b.rpf"));
    Equal(Enumerable.Repeat(expected, 256).ToArray(), Binary(b, "file.bin").ReadLogical());
}
using (var stream = File.OpenRead(Path.Combine(directory, "deferred-disjoint.rpf")))
using (var session = RpfReadSession.Open(stream, "deferred.rpf"))
{
    RpfArchive child = session.OpenNested(Binary(session.Archive, "child.rpf"));
    for (int index = 1; index <= 9; index++)
    {
        byte expected = (byte)(index == 1 ? 'X' : index == 9 ? 'Z' : 'A' + index);
        Equal(Enumerable.Repeat(expected, 256).ToArray(), Binary(child, $"file{index}.bin").ReadLogical());
    }
}
RpfArchive conflict = RpfArchive.Read(File.ReadAllBytes(Path.Combine(directory, "conflict-result.rpf")));
RpfArchive directories = RpfArchive.Read(File.ReadAllBytes(Path.Combine(directory, "directory-additions.rpf")));
foreach ((string path, char expected) in new[] { ("aardvark.bin", 'R'), ("alpha/a.bin", 'A'), ("alpha/b.bin", 'B'),
                                               ("beta/z.bin", 'Z'), ("empty/new.bin", 'E'), ("omega.bin", 'W'), ("pad000.bin", 'P') })
    Equal([(byte)expected], Binary(directories, path).ReadLogical());
Equal(File.ReadAllBytes(Path.Combine(directory, "grown.bin")), Binary(conflict, "plain.bin").ReadLogical());
RpfArchive noRoom = RpfArchive.Read(File.ReadAllBytes(Path.Combine(directory, "no-room.rpf")));
if (noRoom.EnumerateEntries().OfType<RpfFileEntry>().Count() != 2)
    throw new InvalidDataException("Addition should remain unreachable after TOC-space failure.");
RpfArchive xml = RpfArchive.Read(File.ReadAllBytes(Path.Combine(directory, "auto-xml.rpf")), "update.rpf");
if (!Encoding.UTF8.GetString(Binary(xml, "common/data/dlclist.xml").ReadLogical()).Contains("dlcpacks:/car/", StringComparison.Ordinal))
    throw new InvalidDataException("Generated DLC row not readable.");
Console.WriteLine("FiveFury.NET independently decoded C++ nested rebuilds, descendant offsets, disjoint deferred replacements, metadata conflicts, TOC fallback and generated XML.");

if (args.Length >= 2)
{
    string cryptoDirectory = Path.Combine(args[1], "crypto-fixtures");
    using var crypto = new GameCrypto(
        File.ReadAllBytes(Path.Combine(cryptoDirectory, "SandLoader.keys/aes.bin")),
        File.ReadAllBytes(Path.Combine(cryptoDirectory, "SandLoader.keys/ng-decrypt.bin")),
        File.ReadAllBytes(Path.Combine(cryptoDirectory, "SandLoader.keys/ng-encrypt.bin")));
    byte[] plain = File.ReadAllBytes(Path.Combine(cryptoDirectory, "ng-plain.bin"));
    byte[] cipher = File.ReadAllBytes(Path.Combine(cryptoDirectory, "ng-cipher.bin"));
    Equal(cipher, crypto.Encrypt(plain, RpfEncryption.Ng, "TEST.RPF", 0x100000029L));
    Equal(plain, crypto.Decrypt(cipher, RpfEncryption.Ng, "test.rpf", 41));
    Equal(cipher, File.ReadAllBytes(Path.Combine(args[1], "discovery-fixtures/derived-cipher.bin")));
    byte[] syntheticKey = Enumerable.Range(0, 32).Select(i => (byte)i).ToArray();
    byte[] expectedMask = new byte[154069];
    Mask(expectedMask, syntheticKey, encode: true);
    Equal(expectedMask, File.ReadAllBytes(Path.Combine(args[1], "discovery-fixtures/synthetic-mask.bin")));
    RpfArchive encrypted = RpfArchive.Read(File.ReadAllBytes(Path.Combine(cryptoDirectory, "rebuilt.rpf")), "encrypted.rpf", crypto);
    Equal(File.ReadAllBytes(Path.Combine(cryptoDirectory, "grown.bin")), Binary(encrypted, "file.bin").ReadLogical());
    RpfArchive unaligned = RpfArchive.Read(File.ReadAllBytes(Path.Combine(cryptoDirectory, "unaligned-result.rpf")), "unaligned.rpf", crypto);
    Equal(Enumerable.Repeat((byte)'B', 201).ToArray(), Binary(unaligned, "file.bin").ReadLogical());
    RpfArchive aes = RpfArchive.Read(File.ReadAllBytes(Path.Combine(cryptoDirectory, "aes-result.rpf")), "aes.rpf", crypto);
    Equal(File.ReadAllBytes(Path.Combine(cryptoDirectory, "grown.bin")), Binary(aes, "file.bin").ReadLogical());
    using var nestedStream = File.OpenRead(Path.Combine(cryptoDirectory, "nested-result.rpf"));
    using var nestedSession = RpfReadSession.Open(nestedStream, "nested.rpf", crypto);
    RpfArchive child = nestedSession.OpenNested(Binary(nestedSession.Archive, "child.rpf"));
    Equal(File.ReadAllBytes(Path.Combine(cryptoDirectory, "grown.bin")), Binary(child, "file.bin").ReadLogical());
    string aliasDirectory = Path.Combine(cryptoDirectory, "aliased-ng");
    using var aliasCrypto = new GameCrypto(
        File.ReadAllBytes(Path.Combine(aliasDirectory, "SandLoader.keys/aes.bin")),
        File.ReadAllBytes(Path.Combine(aliasDirectory, "SandLoader.keys/ng-decrypt.bin")));
    // The parent intentionally has overlapping entries, which the strict reader rejects.
    int aliasLength = File.ReadAllBytes(Path.Combine(aliasDirectory, "child.rpf")).Length;
    byte[] aliasBytes = File.ReadAllBytes(Path.Combine(aliasDirectory, "patched.rpf"));
    RpfArchive aliasChild = RpfArchive.Read(aliasBytes.AsSpan(512, aliasLength).ToArray(), "first.rpf", aliasCrypto);
    Equal(Enumerable.Repeat((byte)'B', 64).ToArray(), aliasChild.EnumerateEntries().OfType<RpfBinaryFileEntry>().Single().ReadLogical());
    foreach (RpfEncryption mode in new[] { RpfEncryption.Open, RpfEncryption.Aes, RpfEncryption.Ng })
    {
        string cachedDirectory = Path.Combine(cryptoDirectory, "cached-additions", ((uint)mode).ToString());
        byte[] cache = File.ReadAllBytes(Path.Combine(cachedDirectory, "SandLoader/cache/rpf.cache"));
        byte[] physical = File.ReadAllBytes(Path.Combine(cachedDirectory, "patched.rpf"));
        int declaredLength = File.ReadAllBytes(Path.Combine(cachedDirectory, "leaf.rpf")).Length;
        if (BinaryPrimitives.ReadUInt32LittleEndian(cache.AsSpan(68)) != 4 ||
            BinaryPrimitives.ReadUInt32LittleEndian(cache.AsSpan(72)) != 48 ||
            BinaryPrimitives.ReadUInt32LittleEndian(cache.AsSpan(76)) != (uint)mode)
            throw new InvalidDataException("Unexpected expanded cached TOC header.");
        // Build an inspection view: decrypt using the unchanged parent length, then
        // combine the cached table with physical payloads extending beyond that length.
        byte[] view = physical.AsSpan(1024).ToArray();
        cache.AsSpan(64, 16).CopyTo(view);
        crypto.Decrypt(cache.AsSpan(80, 64), mode, "leaf.rpf", declaredLength).CopyTo(view, 16);
        crypto.Decrypt(cache.AsSpan(144, 48), mode, "leaf.rpf", declaredLength).CopyTo(view, 80);
        BinaryPrimitives.WriteUInt32LittleEndian(view.AsSpan(12), (uint)RpfEncryption.Open);
        RpfArchive expanded = RpfArchive.Read(view, "leaf.rpf");
        Equal([], Binary(expanded, "empty000000.bin").ReadLogical());
        Equal(Enumerable.Repeat((byte)'N', 1536).ToArray(), Binary(expanded, "large000000.bin").ReadLogical());
        Equal([(byte)'O'], Binary(expanded, "old.bin").ReadLogical());
    }
    Console.WriteLine("FiveFury.NET independently decoded OPEN/AES/NG cached nested additions using the unchanged parent key length and appended raw payloads.");
    Console.WriteLine("FiveFury.NET independently verified NG encryption/decryption, wrapping key selection and rekeyed archive/payload output using synthetic material.");
}

if (args.Length == 3)
{
    string gameRoot = args[2];
    using var discovered = DiscoverCrypto(gameRoot);
    string label = File.Exists(Path.Combine(gameRoot, "GTA5.exe")) ? "legacy" : "enhanced";
    byte[] nativeCipher = File.ReadAllBytes(Path.Combine(args[1], $"discovery-fixtures/installed-ng-{label}.bin"));
    byte[] plain = Enumerable.Range(0, 64).Select(i => unchecked((byte)(i * 17))).ToArray();
    Equal(plain, discovered.Decrypt(nativeCipher, RpfEncryption.Ng, "test.rpf", 65536));
    using var stock = File.OpenRead(Path.Combine(gameRoot, "update/update.rpf"));
    using var session = RpfReadSession.Open(stock, "update.rpf", discovered);
    if (!session.Archive.EnumerateEntries().Any()) throw new InvalidDataException("No archive entries decoded.");
    Console.WriteLine($"Independent .NET discovery and FiveFury.NET stock TOC/cipher check passed for {label}; no game files or key material were written.");
}

static GameCrypto DiscoverCrypto(string gameRoot)
{
    byte[] key = FindKey(gameRoot);
    string blobPath = Path.Combine(AppContext.BaseDirectory, "ng-material.bin");
    if (!File.Exists(blobPath))
        throw new FileNotFoundException("The installed-game check needs src/data/ng-material.bin (see docs/crypto.md).", blobPath);
    byte[] encoded = File.ReadAllBytes(blobPath);
    Mask(encoded, key, encode: false);
    using var aes = new GameCrypto(key);
    byte[] compressed = aes.Decrypt(encoded, RpfEncryption.Aes, "", 0);
    using var input = new MemoryStream(compressed, writable: false);
    using var deflate = new DeflateStream(input, CompressionMode.Decompress);
    byte[] material = new byte[GameCrypto.NgDecryptionDataSize + 256];
    deflate.ReadExactly(material);
    return new GameCrypto(key, material.AsSpan(0, GameCrypto.NgDecryptionDataSize));
}

static RpfBinaryFileEntry Binary(RpfArchive archive, string path) => archive.Find(path) as RpfBinaryFileEntry
    ?? throw new InvalidDataException($"Binary entry missing: {path}");
static void Equal(byte[] expected, byte[] actual)
{
    if (!expected.AsSpan().SequenceEqual(actual)) throw new InvalidDataException("Unexpected decoded bytes.");
}

static void Mask(byte[] data, byte[] key, bool encode)
{
    uint hash = 0;
    foreach (byte value in key) { hash = unchecked((hash + value) * 1025); hash ^= hash >> 6; }
    hash = unchecked(hash * 9); hash = unchecked((hash ^ (hash >> 11)) * 32769);
    var random = new Random(unchecked((int)hash));
    byte[] mask = new byte[data.Length];
    for (int pass = 0; pass < 4; pass++)
    {
        random.NextBytes(mask);
        for (int i = 0; i < data.Length; i++) data[i] = unchecked((byte)(encode ? data[i] + mask[i] : data[i] - mask[i]));
    }
}

static byte[] FindKey(string gameRoot)
{
    byte[] fingerprint = Convert.FromHexString("a0796128a775720ac204d9819f68c172e3952c6d");
    Span<byte> digest = stackalloc byte[20];
    foreach (string name in new[] { "GTA5.exe", "GTA5_Enhanced.exe" })
    {
        string path = Path.Combine(gameRoot, name);
        if (!File.Exists(path)) continue;
        byte[] executable = File.ReadAllBytes(path);
        for (int offset = 0; offset + 32 <= executable.Length; offset += 8)
        {
            SHA1.HashData(executable.AsSpan(offset, 32), digest);
            if (digest.SequenceEqual(fingerprint)) return executable.AsSpan(offset, 32).ToArray();
        }
    }
    throw new InvalidDataException("Game AES fingerprint not found.");
}
