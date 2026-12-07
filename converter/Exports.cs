// SandLoaderConvert: the C ABI of include/sandloader/sl_convert.h over FiveFury.NET. Bump Abi with that header.
// Every export catches all managed exceptions; nothing may cross into SandLoader's native frames.
using System;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using FiveFury;

namespace SandLoader.Convert;

internal static unsafe class Exports
{
    private const uint Abi = 2;
    private const int Converted = 1, Unchanged = 0, Failed = -1;
    private const uint Ytd = 1, Ydr = 2, Ydd = 3, Yft = 4, Ycd = 5, Ypt = 6, Ybn = 7, Ymap = 8, Ytyp = 9, Ynv = 10, Ynd = 11;
    // META struct infos whose Enhanced form adds padding0 (FiveFury Ymap/EnhancedEntitySchema.cs, Ytyp/EnhancedArchetypeSchema.cs):
    // CEntityDef, CMloInstanceDef, and in YTYP also CBaseArchetypeDef, CTimeArchetypeDef, CMloArchetypeDef.
    private const uint Padding0 = 1941482115;
    private static readonly uint[] MapLayouts = [0xCE501483, 0x09CC28BE];
    private static readonly uint[] TypeLayouts = [0xCE501483, 0x09CC28BE, 0x82D6FC83, 0x76B0C56C, 0x10506455];
    // SandLoader never passes more (convert.hpp convert_input_limit); decoded pages are bounded by FiveFury's default.
    private const ulong InputLimit = 128UL << 20;
    // FiveFury's model objects are not documented as thread-safe; one conversion at a time.
    private static readonly Lock Gate = new();

    [UnmanagedCallersOnly(EntryPoint = "sl_convert_abi", CallConvs = [typeof(CallConvCdecl)])]
    private static uint ConvertAbi() => Abi;

    [UnmanagedCallersOnly(EntryPoint = "sl_convert", CallConvs = [typeof(CallConvCdecl)])]
    private static int Convert(uint kind, uint target, byte* data, ulong size, byte** output, ulong* outputSize, byte* error, uint errorCapacity)
    {
        try
        {
            if (error != null && errorCapacity != 0)
                *error = 0;
            if (output == null || outputSize == null)
                return Report(error, errorCapacity, Failed, "output pointers are required");
            *output = null;
            *outputSize = 0;
            if (data == null && size != 0)
                return Report(error, errorCapacity, Failed, "input pointer is null");
            if (target > (uint)GameTarget.Enhanced)
                return Report(error, errorCapacity, Failed, $"unknown target {target}");
            if (size < 16 || size > InputLimit)
                return Report(error, errorCapacity, Failed, $"input size {size} is outside 16..{InputLimit} bytes");
            byte[]? result;
            string note;
            lock (Gate)
                result = Run(kind, (GameTarget)target, new ReadOnlySpan<byte>(data, (int)size), out note);
            if (result is null)
                return Report(error, errorCapacity, Unchanged, note);
            byte* copy = (byte*)NativeMemory.Alloc((nuint)result.Length);
            result.CopyTo(new Span<byte>(copy, result.Length));
            *output = copy;
            *outputSize = (ulong)result.Length;
            return Converted;
        }
        catch (Exception exception)
        {
            try { return Report(error, errorCapacity, Failed, Describe(exception)); }
            catch { return Failed; }
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "sl_convert_free", CallConvs = [typeof(CallConvCdecl)])]
    private static void Free(byte* pointer)
    {
        try { NativeMemory.Free(pointer); }
        catch { }
    }

    // Reads with the edition inferred from the file itself (RSC7 version; runtime header word for YCD/YBN/YNV/YND; embedded
    // META struct layout for YMAP/YTYP), then writes target. null: nothing to do; note says why.
    private static byte[]? Run(uint kind, GameTarget target, ReadOnlySpan<byte> data, out string note)
    {
        GameTarget source;
        switch (kind)
        {
            case Ytd:
                {
                    var asset = FiveFury.Ytd.Ytd.Read(data);
                    source = asset.Target;
                    note = Same(source, target);
                    return source == target ? null : asset.Write(target);
                }
            case Ydr:
                {
                    var asset = FiveFury.Ydr.Ydr.Read(data);
                    source = asset.Target;
                    note = Same(source, target);
                    return source == target ? null : asset.Write(target);
                }
            case Ydd:
                {
                    var asset = FiveFury.Ydd.Ydd.Read(data);
                    source = asset.Target;
                    note = Same(source, target);
                    return source == target ? null : asset.Write(target);
                }
            case Yft:
                {
                    var asset = FiveFury.Yft.Yft.Read(data);
                    source = asset.Target;
                    note = Same(source, target);
                    return source == target ? null : asset.Write(target);
                }
            case Ycd:
                {
                    var asset = FiveFury.Ycd.Ycd.Read(data);
                    source = asset.Target;
                    note = Same(source, target);
                    return source == target ? null : asset.Write(target);
                }
            case Ypt:
                note = "YPT (particle) conversion is not supported: FiveFury.NET has no YPT reader/writer";
                return null;
            case Ybn:
                {
                    var asset = FiveFury.Ybn.Ybn.Read(data);
                    source = asset.Target ?? throw new InvalidDataException("unrecognized bound header: the edition cannot be determined");
                    note = Same(source, target);
                    return source == target ? null : asset.Write(target);
                }
            case Ynv:
                {
                    var asset = FiveFury.Ynv.Ynv.Read(data);
                    source = asset.Target;
                    note = Same(source, target);
                    return source == target ? null : asset.Write(target);
                }
            case Ynd:
                {
                    var asset = FiveFury.Ynd.Ynd.Read(data);
                    source = asset.Target;
                    note = Same(source, target);
                    return source == target ? null : asset.Write(target);
                }
            case Ymap:
            case Ytyp:
                {
                    // PSO and other non-RSC7 metadata never reaches the bridge from SandLoader; it is used as it is.
                    if (!data.StartsWith("RSC7"u8))
                    {
                        note = "not an RSC7 META resource; used as it is";
                        return null;
                    }
                    GameTarget? layout = Layout(FiveFury.Meta.MetaFile.Read(data).Schema, kind == Ymap ? MapLayouts : TypeLayouts);
                    if (layout is null)
                    {
                        note = "no edition-specific META struct in the file (same layout in both editions)";
                        return null;
                    }
                    source = layout.Value;
                    note = Same(source, target);
                    if (source == target)
                        return null;
                    return kind == Ymap ? FiveFury.Ymap.Ymap.Read(data).Write(target) : FiveFury.Ytyp.Ytyp.Read(data).Write(target);
                }
            default:
                throw new ArgumentOutOfRangeException(nameof(kind), $"unknown kind {kind}");
        }
    }

    private static string Same(GameTarget source, GameTarget target) => $"already {source} (requested {target})";

    // Enhanced when every edition-specific struct the file embeds has padding0, Legacy when one lacks it, null without any.
    private static GameTarget? Layout(FiveFury.Meta.MetaSchema schema, uint[] structs)
    {
        GameTarget? result = null;
        foreach (uint name in structs)
        {
            if (!schema.StructuresByHash.TryGetValue(name, out var info))
                continue;
            bool padded = false;
            foreach (var field in info.Entries)
                padded |= field.NameHash == Padding0;
            if (!padded)
                return GameTarget.Legacy;
            result = GameTarget.Enhanced;
        }
        return result;
    }

    private static string Describe(Exception exception)
    {
        var text = new StringBuilder();
        for (Exception? current = exception; current != null && text.Length < 2048; current = current.InnerException)
        {
            if (text.Length != 0)
                text.Append(" <- ");
            text.Append(current.GetType().Name).Append(": ").Append(current.Message);
        }
        return text.ToString();
    }

    // UTF-8, truncated on a character boundary to errorCapacity-1 bytes, always NUL-terminated when there is room.
    private static int Report(byte* error, uint errorCapacity, int status, string message)
    {
        if (error == null || errorCapacity == 0)
            return status;
        var destination = new Span<byte>(error, (int)Math.Min(errorCapacity, int.MaxValue));
        int written = 0;
        Span<byte> encoded = stackalloc byte[4];
        foreach (Rune rune in message.EnumerateRunes())
        {
            int length = rune.EncodeToUtf8(encoded);
            if (written + length > destination.Length - 1)
                break;
            encoded[..length].CopyTo(destination[written..]);
            written += length;
        }
        destination[written] = 0;
        return status;
    }
}
