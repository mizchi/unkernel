// SPDX-License-Identifier: MIT
// Copyright (C) 2026 mizchi
// Copyright (C) 2026 Pooya Parsa <pooya@pi0.io>

// The SDK's Wasm SIMD helpers (simd.ts). The host copies its input into
// scratch, calls one function, and reads any output back from scratch.
// The build links data from address 16 (--global-base), since a Zig pointer
// may not be 0, and gives the module two pages to hold it.

const Bytes = @Vector(16, u8);
var scratch: [65536]u8 align(16) = undefined;

export fn scratchOffset() usize {
    return @intFromPtr(&scratch);
}

/// 1 when the first `length` bytes are all zero; `length` is whole 64-byte groups.
export fn isZero(length: usize) u32 {
    const group = 4 * @sizeOf(Bytes);
    if (length > scratch.len or length % group != 0) return 0;
    var i: usize = 0;
    while (i < length) : (i += group) {
        const lanes: *const [4]Bytes = @ptrCast(@alignCast(&scratch[i]));
        const any = lanes[0] | lanes[1] | lanes[2] | lanes[3];
        if (@reduce(.Or, any != @as(Bytes, @splat(0)))) return 0;
    }
    return 1;
}

/// XRGB8888 to RGBA with alpha 255, in place; `length` is whole 16-byte vectors.
export fn rgba(length: usize) void {
    const order: @Vector(16, i32) = .{ 2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15 };
    const alpha: Bytes = .{ 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255 };
    if (length > scratch.len or length % @sizeOf(Bytes) != 0) return;
    var i: usize = 0;
    while (i < length) : (i += @sizeOf(Bytes)) {
        const lanes: *Bytes = @ptrCast(@alignCast(&scratch[i]));
        lanes.* = @shuffle(u8, lanes.*, undefined, order) | alpha;
    }
}

/// The sum of the big-endian 16-bit words of an Internet checksum, unfolded;
/// an odd last byte is padded with zero.
export fn sum16(length: usize) u32 {
    const Words = @Vector(8, u16);
    // One IPv4 packet's length fits in a 16-bit field, and its sum in u32.
    if (length > 65535) return 0;
    var accum: @Vector(8, u32) = @splat(0);
    var i: usize = 0;
    while (i + @sizeOf(Words) <= length) : (i += @sizeOf(Words)) {
        const lanes: *const Words = @ptrCast(@alignCast(&scratch[i]));
        const shift: @Vector(8, u4) = @splat(8);
        const network = (lanes.* << shift) | (lanes.* >> shift);
        accum += @intCast(network);
    }
    var sum: u32 = @reduce(.Add, accum);
    while (i + 1 < length) : (i += 2) sum += (@as(u32, scratch[i]) << 8) | scratch[i + 1];
    if (i < length) sum += @as(u32, scratch[i]) << 8;
    return sum;
}

/// Signed 16-bit little-endian PCM to f32 in [-1, 1), for up to 8192
/// samples: the samples are at the start of scratch and the floats go to
/// byte 16384 on. 1 when every sample was zero.
export fn pcmS16(count: usize) u32 {
    const Input = @Vector(8, i16);
    const Output = @Vector(4, f32);
    const out: *[8192]f32 = @ptrCast(@alignCast(&scratch[2 * 8192]));
    if (count > out.len) return 0;
    const scale: Output = @splat(1.0 / 32768.0);
    const low: @Vector(4, i32) = .{ 0, 1, 2, 3 };
    const high: @Vector(4, i32) = .{ 4, 5, 6, 7 };
    var any: Input = @splat(0);
    var i: usize = 0;
    while (i + 8 <= count) : (i += 8) {
        const source: *const Input = @ptrCast(@alignCast(&scratch[i * 2]));
        const target: *[2]Output = @ptrCast(@alignCast(&out[i]));
        const lanes = source.*;
        any |= lanes;
        target[0] = @as(Output, @floatFromInt(@shuffle(i16, lanes, undefined, low))) * scale;
        target[1] = @as(Output, @floatFromInt(@shuffle(i16, lanes, undefined, high))) * scale;
    }
    var silent = !@reduce(.Or, any != @as(Input, @splat(0)));
    while (i < count) : (i += 1) {
        const sample: *const i16 = @ptrCast(@alignCast(&scratch[i * 2]));
        out[i] = @as(f32, @floatFromInt(sample.*)) / 32768.0;
        silent = silent and sample.* == 0;
    }
    return @intFromBool(silent);
}
