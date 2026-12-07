// Synthetic conversion fixtures (one triangle, one 4x4 BC1 texture, one static animation, a composite collision, a
// one-triangle navmesh, two linked path nodes, a map with entities, an archetype catalog with an interior), modelled on
// FiveFury.NET's tools/AbiFixtures. legacy.<ext> are what SandLoader converts; enhanced.<ext> check the already-Enhanced
// path (the bridge returns them unchanged); legacy-empty.ymap has no entity, so no edition-specific META layout.
using System.Numerics;
using FiveFury;
using FiveFury.Animations;
using FiveFury.Bounds;
using FiveFury.Drawables;
using FiveFury.Textures;
using FiveFury.Ymap;
using FiveFury.Ynd;
using FiveFury.Ynv;
using FiveFury.Ytyp;
using CommonFury.Animations;
using CommonFury.Numerics;
using CommonFury.Textures;

if (args.Length != 1)
{
    Console.Error.WriteLine("usage: MakeConvertFixtures OUTPUT_DIRECTORY");
    return 2;
}
string directory = args[0];
Directory.CreateDirectory(directory);
foreach (GameTarget target in new[] { GameTarget.Legacy, GameTarget.Enhanced })
{
    string prefix = Path.Combine(directory, target == GameTarget.Legacy ? "legacy" : "enhanced");
    var builder = new DrawableBuilder();
    var model = new DrawableModelInput();
    model.Meshes.Add(new DrawableMeshInput([Vector3.Zero, Vector3.UnitX, Vector3.UnitY], [0, 1, 2]));
    builder.Models.Add(model);
    Drawable drawable = builder.Build(target);
    File.WriteAllBytes(prefix + ".ydr", new FiveFury.Ydr.Ydr(drawable, target).Write());
    WriteWorld(prefix, target);
    if (target == GameTarget.Enhanced)
        continue;
    var ydd = new FiveFury.Ydd.Ydd(target);
    ydd.Drawables.Add(new(new("triangle"), drawable));
    File.WriteAllBytes(prefix + ".ydd", ydd.Write());
    // Two frames (one interval) over 1/30 s: the smallest animation FiveFury.NET accepts.
    var animation = new Animation { Name = "motion", FrameCount = 2, Duration = 1f / 30f };
    animation.Tracks.Add(new(17, AnimationTrackId.BoneTranslation, AnimationTrackFormat.Vector3));
    var sequence = new AnimationSequence(2);
    var track = new SequenceTrack();
    track.Channels.Add(new StaticVector3Channel(new(1, 2, 3)));
    sequence.Tracks.Add(track);
    animation.Sequences.Add(sequence);
    var ycd = new FiveFury.Ycd.Ycd(target);
    ycd.Animations.Add(new(new("motion_key"), animation));
    File.WriteAllBytes(prefix + ".ycd", ycd.Write());
    Drawable fragmentDrawable = drawable.Clone(target);
    fragmentDrawable.Name = null;
    var fragment = new FiveFury.Yft.Yft(target) { MainDrawable = new(fragmentDrawable), GravityFactor = 1 };
    File.WriteAllBytes(prefix + ".yft", fragment.Write());
    var textures = new TextureDictionary();
    textures.Textures.Add(new Texture("diffuse", 4, 4, TextureFormat.BC1Unorm, 1, [1, 2, 3, 4, 5, 6, 7, 8]));
    File.WriteAllBytes(prefix + ".ytd", new FiveFury.Ytd.Ytd(textures, target).Write());
}
File.WriteAllBytes(Path.Combine(directory, "legacy-empty.ymap"), new Ymap { Name = new("sandloader_empty") }.Write(GameTarget.Legacy));
Console.WriteLine($"Wrote Legacy YTD/YDR/YDD/YFT/YCD/YBN/YMAP/YTYP/YNV/YND and Enhanced YDR/YBN/YMAP/YTYP/YNV/YND (plus -hd/-box YBN) to {directory}");
return 0;

// Collision, navmesh, paths, map and archetypes: the formats with one RSC7 version in both editions.
static void WriteWorld(string prefix, GameTarget target)
{
    var composite = new BoundComposite();
    composite.Children.Add(new(new BoundBox(new Aabb3(new(-1, -1, 0), new(1, 1, 2)))));
    composite.Children.Add(new(new BoundSphere(new(0, 0, 3), 1)));
    File.WriteAllBytes(prefix + ".ybn", new FiveFury.Ybn.Ybn(composite, target).Write());
    // Live collision reader checks: a high-detail composite (every child typed MapWeapon = 2, the game's box class 1)
    // and a collision whose root is not a composite (the game would create no physics instance from it).
    var detailed = new BoundComposite();
    detailed.Children.Add(new(new BoundBox(new Aabb3(new(2, 3, 4), new(5, 6, 7)))) { Flags = new(BoundCompositeFlags.MapWeapon, BoundCompositeFlags.None) });
    File.WriteAllBytes(prefix + "-hd.ybn", new FiveFury.Ybn.Ybn(detailed, target).Write());
    File.WriteAllBytes(prefix + "-box.ybn", new FiveFury.Ybn.Ybn(new BoundBox(new Aabb3(new(-2, -2, -2), new(2, 2, 2))), target).Write());
    var mesh = YnvAuthoring.BuildCell([new YnvSourcePolygon([new(0, 0, 0), new(4, 0, 0), new(0, 4, 0)])], target).Mesh;
    File.WriteAllBytes(prefix + ".ynv", mesh.Write());
    var ped = new YndNode { Position = new(10, 10, 0), Special = YndNodeSpecialType.PedCrossing };
    var road = new YndNode { Position = new(20, 10, 0) };
    road.Links.Add(new(ped) { Width = 3, LanesToOtherNode = 2 });
    var paths = new FiveFury.Ynd.Ynd(target);
    paths.Nodes.AddRange([ped, road]);
    File.WriteAllBytes(prefix + ".ynd", paths.Write());
    var map = new Ymap { Name = new("sandloader_map") };
    map.Entities.Add(new EntityDef { ArchetypeName = new("prop_sandloader"), Position = new(1, 2, 3), LodDistance = 100 });
    map.Entities.Add(new EntityDef { ArchetypeName = new("prop_sandloader_b"), Position = new(-4, 5, 6), LodDistance = 50, ScaleXY = 2 });
    File.WriteAllBytes(prefix + ".ymap", map.Write(target));
    var room = new EntityDef { ArchetypeName = new("prop_sandloader"), Position = new(0, 0, 1), LodDistance = 30 };
    var interior = new MloArchetypeDef { Name = new("sandloader_interior"), Bounds = new(new(-5), new(5)), LodDistance = 100,
        Rooms = { new() { Name = "limbo" } } };
    interior.Entities.Add(room);
    interior.Rooms[0].AttachedObjects.Add(room);
    var catalog = new FiveFury.Ytyp.Ytyp { Name = new("sandloader_types") };
    catalog.Archetypes.Add(new BaseArchetypeDef { Name = new("prop_sandloader"), AssetType = ArchetypeAssetType.Assetless,
        Bounds = new(new(-1), new(1)), LodDistance = 100 });
    catalog.Archetypes.Add(interior);
    File.WriteAllBytes(prefix + ".ytyp", catalog.Write(target));
}
