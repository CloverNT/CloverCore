const WIRE_MAGIC_0 = 0x43; // 'C'
const WIRE_MAGIC_1 = 0x57; // 'W'
const WIRE_VERSION = 1;
const WIRE_HEADER_BYTES = 12;

export const WireFlags = {
    None: 0x00,
    ErrorFrame: 0x01,
    TupleArgs: 0x02,
} as const;

export const WireErrorCode = {
    TypeMismatch: 1,
    IntegerOverflow: 2,
    ArityMismatch: 3,
    InvalidEnumValue: 4,
    NullNotAllowed: 5,
    MissingField: 6,
    ObjectRevoked: 7,
    ReadonlyViolation: 8,
    CrossThreadSyncCallForbidden: 9,
    PromiseReturnedToSyncCaller: 10,
    CyclicReference: 11,
    UnsupportedType: 12,
    MemberNotFound: 13,
    ExecutionFailed: 14,
    BorrowExpired: 15,
    InvalidArgument: 16,
    PluginUnloading: 17,
    PermissionDenied: 18,
    BufferDetached: 19,
    WireCorrupted: 20,
    SchemaMismatch: 21,
    StreamClosed: 22,
    StreamFull: 23,
    EndpointNotFound: 24,
    EndpointAlreadyExists: 25,
} as const;

const FNV_OFFSET_BASIS = 0xCBF29CE484222325n;
const FNV_PRIME = 0x100000001B3n;
const U64_MASK = 0xFFFFFFFFFFFFFFFFn;

let cachedTextEncoder: TextEncoder | null = null;
let cachedTextDecoder: TextDecoder | null = null;

function encodeUtf8(str: string): Uint8Array {
    if (typeof TextEncoder === "function") {
        cachedTextEncoder ??= new TextEncoder();
        return cachedTextEncoder.encode(str);
    }
    const out: number[] = [];
    for (let i = 0; i < str.length; i++) {
        let code = str.charCodeAt(i);
        if (code >= 0xD800 && code <= 0xDBFF && i + 1 < str.length) {
            const low = str.charCodeAt(i + 1);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                code = (code - 0xD800 << 10) + (low - 0xDC00) + 0x10000;
                i++;
            }
        }
        if (code <= 0x7F) {
            out.push(code);
        }
        else if (code <= 0x7FF) {
            out.push(0xC0 | code >> 6, 0x80 | code & 0x3F);
        }
        else if (code <= 0xFFFF) {
            out.push(0xE0 | code >> 12, 0x80 | code >> 6 & 0x3F, 0x80 | code & 0x3F);
        }
        else {
            out.push(
                0xF0 | code >> 18,
                0x80 | code >> 12 & 0x3F,
                0x80 | code >> 6 & 0x3F,
                0x80 | code & 0x3F,
            );
        }
    }
    return new Uint8Array(out);
}

function decodeUtf8(bytes: Uint8Array): string {
    if (typeof TextDecoder === "function") {
        cachedTextDecoder ??= new TextDecoder("utf-8", { fatal: true });
        return cachedTextDecoder.decode(bytes);
    }
    let out = "";
    let i = 0;
    while (i < bytes.length) {
        const b0 = bytes[i++];
        if (b0 < 0x80) {
            out += String.fromCharCode(b0);
        }
        else if ((b0 & 0xE0) === 0xC0) {
            if (i >= bytes.length)
                throw new Error("truncated utf-8");
            const b1 = bytes[i++];
            if ((b1 & 0xC0) !== 0x80)
                throw new Error("invalid utf-8");
            const cp = (b0 & 0x1F) << 6 | b1 & 0x3F;
            if (cp < 0x80)
                throw new Error("overlong utf-8");
            out += String.fromCharCode(cp);
        }
        else if ((b0 & 0xF0) === 0xE0) {
            if (i + 1 >= bytes.length)
                throw new Error("truncated utf-8");
            const b1 = bytes[i++];
            const b2 = bytes[i++];
            if ((b1 & 0xC0) !== 0x80 || (b2 & 0xC0) !== 0x80)
                throw new Error("invalid utf-8");
            const cp = (b0 & 0x0F) << 12 | (b1 & 0x3F) << 6 | b2 & 0x3F;
            if (cp < 0x800 || cp >= 0xD800 && cp <= 0xDFFF)
                throw new Error("invalid utf-8");
            out += String.fromCharCode(cp);
        }
        else if ((b0 & 0xF8) === 0xF0) {
            if (i + 2 >= bytes.length)
                throw new Error("truncated utf-8");
            const b1 = bytes[i++];
            const b2 = bytes[i++];
            const b3 = bytes[i++];
            if ((b1 & 0xC0) !== 0x80 || (b2 & 0xC0) !== 0x80 || (b3 & 0xC0) !== 0x80)
                throw new Error("invalid utf-8");
            const cp = (b0 & 0x07) << 18 | (b1 & 0x3F) << 12 | (b2 & 0x3F) << 6 | b3 & 0x3F;
            if (cp < 0x10000 || cp > 0x10FFFF)
                throw new Error("invalid utf-8");
            const adj = cp - 0x10000;
            out += String.fromCharCode(0xD800 + (adj >> 10), 0xDC00 + (adj & 0x3FF));
        }
        else {
            throw new Error("invalid utf-8");
        }
    }
    return out;
}

const IS_LITTLE_ENDIAN = (() => {
    const u16 = new Uint16Array([0x0102]);
    return new Uint8Array(u16.buffer)[0] === 0x02;
})();

export function fnv1a64(signature: string): bigint {
    const bytes = encodeUtf8(signature);
    let hash = FNV_OFFSET_BASIS;
    for (const byte of bytes) {
        hash ^= BigInt(byte);
        hash = hash * FNV_PRIME & U64_MASK;
    }
    return hash;
}

export class WireError extends Error {
    readonly code: number;
    readonly category: number;

    constructor(code: number, message: string, category = 5 /* ErrorCategory::Bridge */) {
        super(message);
        this.name = "WireError";
        this.code = code;
        this.category = category;
    }
}

export class WireWriter {
    private buf: Uint8Array;
    private view: DataView;
    private pos = 0;

    constructor(initialCapacity = 128) {
        const cap = Math.max(32, initialCapacity);
        this.buf = new Uint8Array(cap);
        this.view = new DataView(this.buf.buffer);
    }

    get length(): number {
        return this.pos;
    }

    writeHeader(flags: number, schemaHash: bigint): void {
        this.ensure(WIRE_HEADER_BYTES);
        this.buf[this.pos] = WIRE_MAGIC_0;
        this.buf[this.pos + 1] = WIRE_MAGIC_1;
        this.buf[this.pos + 2] = WIRE_VERSION;
        this.buf[this.pos + 3] = flags & 0xFF;
        this.view.setBigUint64(this.pos + 4, schemaHash & U64_MASK, true);
        this.pos += WIRE_HEADER_BYTES;
    }

    writeU8(v: number): void {
        this.ensure(1);
        this.buf[this.pos++] = v & 0xFF;
    }

    writeI8(v: number): void {
        this.ensure(1);
        this.view.setInt8(this.pos, v);
        this.pos += 1;
    }

    writeI16(v: number): void {
        this.ensure(2);
        this.view.setInt16(this.pos, v, true);
        this.pos += 2;
    }

    writeU16(v: number): void {
        this.ensure(2);
        this.view.setUint16(this.pos, v, true);
        this.pos += 2;
    }

    writeI32(v: number): void {
        this.ensure(4);
        this.view.setInt32(this.pos, v, true);
        this.pos += 4;
    }

    writeU32(v: number): void {
        this.ensure(4);
        this.view.setUint32(this.pos, v >>> 0, true);
        this.pos += 4;
    }

    writeI64(v: bigint | number): void {
        this.ensure(8);
        this.view.setBigInt64(this.pos, typeof v === "bigint"
            ? v
            : BigInt(Math.trunc(v)), true);
        this.pos += 8;
    }

    writeU64(v: bigint | number): void {
        this.ensure(8);
        const bv = typeof v === "bigint"
            ? v
            : BigInt(Math.trunc(v));
        if (bv < 0n) {
            throw new WireError(WireErrorCode.IntegerOverflow, "u64 value cannot be negative");
        }
        this.view.setBigUint64(this.pos, bv, true);
        this.pos += 8;
    }

    writeF32(v: number): void {
        this.ensure(4);
        this.view.setFloat32(this.pos, v, true);
        this.pos += 4;
    }

    writeF64(v: number): void {
        this.ensure(8);
        this.view.setFloat64(this.pos, v, true);
        this.pos += 8;
    }

    writeVarUint(value: number): void {
        if (!Number.isInteger(value) || value < 0) {
            throw new WireError(WireErrorCode.InvalidArgument, `invalid varuint length: ${String(value)}`);
        }
        this.ensure(10);
        let v = value;
        while (v >= 0x80) {
            this.buf[this.pos++] = v & 0x7F | 0x80;
            v = Math.floor(v / 128);
        }
        this.buf[this.pos++] = v & 0x7F;
    }

    writeRawBytes(bytes: Uint8Array): void {
        if (bytes.byteLength === 0) {
            return;
        }
        this.ensure(bytes.byteLength);
        this.buf.set(bytes, this.pos);
        this.pos += bytes.byteLength;
    }

    writeString(str: string): void {
        const encoded = encodeUtf8(str);
        this.writeVarUint(encoded.byteLength);
        this.writeRawBytes(encoded);
    }

    finish(): Uint8Array {
        return this.buf.subarray(0, this.pos);
    }

    private ensure(extra: number): void {
        const needed = this.pos + extra;
        if (needed <= this.buf.length) {
            return;
        }
        let nextCap = this.buf.length * 2;
        while (nextCap < needed) {
            nextCap *= 2;
        }
        const next = new Uint8Array(nextCap);
        next.set(this.buf.subarray(0, this.pos));
        this.buf = next;
        this.view = new DataView(next.buffer);
    }
}

export class WireReader {
    private readonly buf: Uint8Array;
    private readonly view: DataView;
    private pos = 0;

    constructor(frame: Uint8Array) {
        this.buf = frame;
        this.view = new DataView(frame.buffer, frame.byteOffset, frame.byteLength);
    }

    get remaining(): number {
        return this.buf.byteLength - this.pos;
    }

    readHeader(): { flags: number; schemaHash: bigint } {
        this.requireBytes(WIRE_HEADER_BYTES);
        if (this.buf[this.pos] !== WIRE_MAGIC_0 || this.buf[this.pos + 1] !== WIRE_MAGIC_1) {
            throw new WireError(WireErrorCode.WireCorrupted, "invalid CloverWire magic header");
        }
        const ver = this.buf[this.pos + 2];
        if (ver !== WIRE_VERSION) {
            throw new WireError(WireErrorCode.WireCorrupted, `unsupported CloverWire version ${ver}`);
        }
        const flags = this.buf[this.pos + 3];
        const schemaHash = this.view.getBigUint64(this.pos + 4, true);
        this.pos += WIRE_HEADER_BYTES;
        return { flags, schemaHash };
    }

    readU8(): number {
        this.requireBytes(1);
        return this.buf[this.pos++];
    }

    readI8(): number {
        this.requireBytes(1);
        const v = this.view.getInt8(this.pos);
        this.pos += 1;
        return v;
    }

    readI16(): number {
        this.requireBytes(2);
        const v = this.view.getInt16(this.pos, true);
        this.pos += 2;
        return v;
    }

    readU16(): number {
        this.requireBytes(2);
        const v = this.view.getUint16(this.pos, true);
        this.pos += 2;
        return v;
    }

    readI32(): number {
        this.requireBytes(4);
        const v = this.view.getInt32(this.pos, true);
        this.pos += 4;
        return v;
    }

    readU32(): number {
        this.requireBytes(4);
        const v = this.view.getUint32(this.pos, true);
        this.pos += 4;
        return v;
    }

    readI64(): bigint {
        this.requireBytes(8);
        const v = this.view.getBigInt64(this.pos, true);
        this.pos += 8;
        return v;
    }

    readU64(): bigint {
        this.requireBytes(8);
        const v = this.view.getBigUint64(this.pos, true);
        this.pos += 8;
        return v;
    }

    readF32(): number {
        this.requireBytes(4);
        const v = this.view.getFloat32(this.pos, true);
        this.pos += 4;
        return v;
    }

    readF64(): number {
        this.requireBytes(8);
        const v = this.view.getFloat64(this.pos, true);
        this.pos += 8;
        return v;
    }

    readVarUint(): number {
        let result = 0;
        let multiplier = 1;
        for (let i = 0; i < 8; i++) {
            const byte = this.readU8();
            result += (byte & 0x7F) * multiplier;
            if ((byte & 0x80) === 0) {
                if (!Number.isSafeInteger(result)) {
                    throw new WireError(WireErrorCode.WireCorrupted, "varuint exceeds safe integer range");
                }
                return result;
            }
            multiplier *= 128;
        }
        throw new WireError(WireErrorCode.WireCorrupted, "malformed varuint in CloverWire frame");
    }

    readRawBytes(length: number): Uint8Array {
        this.requireBytes(length);
        const slice = this.buf.subarray(this.pos, this.pos + length);
        this.pos += length;
        return slice;
    }

    readString(): string {
        const byteLen = this.readVarUint();
        const bytes = this.readRawBytes(byteLen);
        try {
            return decodeUtf8(bytes);
        }
        catch {
            throw new WireError(WireErrorCode.WireCorrupted, "invalid UTF-8 string in CloverWire frame");
        }
    }

    private requireBytes(n: number): void {
        if (this.pos + n > this.buf.byteLength) {
            throw new WireError(WireErrorCode.WireCorrupted, "unexpected end of CloverWire frame");
        }
    }
}

export interface WireSchema<T> {
    readonly signature: string;
    readonly hash: bigint;
    readonly optionalInner?: WireSchema<any>;

    encodeBody: (writer: WireWriter, value: T) => void;

    decodeBody: (reader: WireReader) => T;
}

function makeSchema<T>(
    signature: string,
    encodeBody: (writer: WireWriter, value: T) => void,
    decodeBody: (reader: WireReader) => T,
    optionalInner?: WireSchema<any>,
): WireSchema<T> {
    return Object.freeze({
        signature,
        hash: fnv1a64(signature),
        optionalInner,
        encodeBody,
        decodeBody,
    });
}

interface TypedArrayCtor<A extends ArrayBufferView> {
    readonly BYTES_PER_ELEMENT: number;
    new(length: number): A;
    new(buffer: ArrayBufferLike, byteOffset?: number, length?: number): A;
}

function makeTypedArraySchema<A extends ArrayBufferView & { readonly length: number }>(
    elemToken: string,
    Ctor: TypedArrayCtor<A>,
    writeElem: (writer: WireWriter, view: DataView, byteOffset: number) => void,
    readElem: (reader: WireReader, outView: DataView, byteOffset: number) => void,
): WireSchema<A> {
    const elemBytes = Ctor.BYTES_PER_ELEMENT;
    return makeSchema<A>(
        `typed<${elemToken}>`,
        (w, arr) => {
            w.writeVarUint(arr.length);
            if (arr.length === 0) {
                return;
            }
            if (IS_LITTLE_ENDIAN || elemBytes === 1) {
                w.writeRawBytes(new Uint8Array(arr.buffer, arr.byteOffset, arr.byteLength));
                return;
            }
            const srcView = new DataView(arr.buffer, arr.byteOffset, arr.byteLength);
            for (let i = 0; i < arr.length; i++) {
                writeElem(w, srcView, i * elemBytes);
            }
        },
        r => {
            const count = r.readVarUint();
            if (count === 0) {
                return new Ctor(0);
            }
            const totalBytes = count * elemBytes;
            if (IS_LITTLE_ENDIAN || elemBytes === 1) {
                const raw = r.readRawBytes(totalBytes);
                const copy = new Uint8Array(totalBytes);
                copy.set(raw);
                return new Ctor(copy.buffer, 0, count);
            }
            const out = new Ctor(count);
            const outView = new DataView(out.buffer, out.byteOffset, out.byteLength);
            for (let i = 0; i < count; i++) {
                readElem(r, outView, i * elemBytes);
            }
            return out;
        },
    );
}

export type InferWire<S> = S extends WireSchema<infer T> ? T : never;

type OptionalFieldKeys<Shape extends Record<string, WireSchema<any>>> = {
    [K in keyof Shape]: Shape[K] extends { readonly optionalInner: WireSchema<any> } ? K : never;
}[keyof Shape];

type RequiredFieldKeys<Shape extends Record<string, WireSchema<any>>> = Exclude<
    keyof Shape,
    OptionalFieldKeys<Shape>
>;

export type InferStruct<Shape extends Record<string, WireSchema<any>>> = {
    [K in RequiredFieldKeys<Shape>]: InferWire<Shape[K]>;
} & {
    [K in OptionalFieldKeys<Shape>]?: InferWire<Shape[K]>;
};

export interface WireVariantValue<Alts extends readonly WireSchema<any>[]> {
    readonly index: number;
    readonly value: InferWire<Alts[number]>;
}

const voidSchema = makeSchema<void>(
    "void",
    () => {
    },
    () => {},
);

const boolSchema = makeSchema<boolean>(
    "bool",
    (w, v) => w.writeU8(v ? 1 : 0),
    r => r.readU8() !== 0,
);

const i8Schema = makeSchema<number>("i8", (w, v) => w.writeI8(v), r => r.readI8());
const u8Schema = makeSchema<number>("u8", (w, v) => w.writeU8(v), r => r.readU8());
const i16Schema = makeSchema<number>("i16", (w, v) => w.writeI16(v), r => r.readI16());
const u16Schema = makeSchema<number>("u16", (w, v) => w.writeU16(v), r => r.readU16());
const i32Schema = makeSchema<number>("i32", (w, v) => w.writeI32(v), r => r.readI32());
const u32Schema = makeSchema<number>("u32", (w, v) => w.writeU32(v), r => r.readU32());
const i64Schema = makeSchema<bigint>("i64", (w, v) => w.writeI64(v), r => r.readI64());
const u64Schema = makeSchema<bigint>("u64", (w, v) => w.writeU64(v), r => r.readU64());
const f32Schema = makeSchema<number>("f32", (w, v) => w.writeF32(v), r => r.readF32());
const f64Schema = makeSchema<number>("f64", (w, v) => w.writeF64(v), r => r.readF64());

const strSchema = makeSchema<string>(
    "str",
    (w, v) => w.writeString(v),
    r => r.readString(),
);

const bytesSchema = makeSchema<Uint8Array>(
    "bytes",
    (w, v) => {
        w.writeVarUint(v.byteLength);
        w.writeRawBytes(v);
    },
    r => {
        const len = r.readVarUint();
        const slice = r.readRawBytes(len);
        const out = new Uint8Array(len);
        out.set(slice);
        return out;
    },
);

export const Wire = Object.freeze({
    void: voidSchema,
    bool: boolSchema,
    i8: i8Schema,
    u8: u8Schema,
    i16: i16Schema,
    u16: u16Schema,
    i32: i32Schema,
    u32: u32Schema,
    i64: i64Schema,
    u64: u64Schema,
    f32: f32Schema,
    f64: f64Schema,
    str: strSchema,
    bytes: bytesSchema,

    u8Array: makeTypedArraySchema(
        "u8",
        Uint8Array,
        (w, v, off) => w.writeU8(v.getUint8(off)),
        (_r, out, _off) => void out,
    ),
    i8Array: makeTypedArraySchema(
        "i8",
        Int8Array,
        (w, v, off) => w.writeI8(v.getInt8(off)),
        (_r, out, _off) => void out,
    ),
    i16Array: makeTypedArraySchema(
        "i16",
        Int16Array,
        (w, v, off) => w.writeI16(v.getInt16(off, false)),
        (r, out, off) => out.setInt16(off, r.readI16(), false),
    ),
    u16Array: makeTypedArraySchema(
        "u16",
        Uint16Array,
        (w, v, off) => w.writeU16(v.getUint16(off, false)),
        (r, out, off) => out.setUint16(off, r.readU16(), false),
    ),
    i32Array: makeTypedArraySchema(
        "i32",
        Int32Array,
        (w, v, off) => w.writeI32(v.getInt32(off, false)),
        (r, out, off) => out.setInt32(off, r.readI32(), false),
    ),
    u32Array: makeTypedArraySchema(
        "u32",
        Uint32Array,
        (w, v, off) => w.writeU32(v.getUint32(off, false)),
        (r, out, off) => out.setUint32(off, r.readU32(), false),
    ),
    i64Array: makeTypedArraySchema(
        "i64",
        BigInt64Array,
        (w, v, off) => w.writeI64(v.getBigInt64(off, false)),
        (r, out, off) => out.setBigInt64(off, r.readI64(), false),
    ),
    u64Array: makeTypedArraySchema(
        "u64",
        BigUint64Array,
        (w, v, off) => w.writeU64(v.getBigUint64(off, false)),
        (r, out, off) => out.setBigUint64(off, r.readU64(), false),
    ),
    f32Array: makeTypedArraySchema(
        "f32",
        Float32Array,
        (w, v, off) => w.writeF32(v.getFloat32(off, false)),
        (r, out, off) => out.setFloat32(off, r.readF32(), false),
    ),
    f64Array: makeTypedArraySchema(
        "f64",
        Float64Array,
        (w, v, off) => w.writeF64(v.getFloat64(off, false)),
        (r, out, off) => out.setFloat64(off, r.readF64(), false),
    ),

    optional<T>(inner: WireSchema<T>): WireSchema<T | undefined | null> {
        return makeSchema<T | undefined | null>(
            `opt<${inner.signature}>`,
            (w, v) => {
                if (v === undefined || v === null) {
                    w.writeU8(0);
                }
                else {
                    w.writeU8(1);
                    inner.encodeBody(w, v);
                }
            },
            r => {
                const present = r.readU8();
                return present === 0
                    ? undefined
                    : inner.decodeBody(r);
            },
            inner,
        );
    },

    vector<T>(elem: WireSchema<T>): WireSchema<T[]> {
        return makeSchema<T[]>(
            `vec<${elem.signature}>`,
            (w, arr) => {
                w.writeVarUint(arr.length);
                for (const element of arr) {
                    elem.encodeBody(w, element);
                }
            },
            r => {
                const count = r.readVarUint();
                const out: T[] = [];
                for (let i = 0; i < count; i++) {
                    out.push(elem.decodeBody(r));
                }
                return out;
            },
        );
    },

    fixedArray<T>(elem: WireSchema<T>, length: number): WireSchema<T[]> {
        return makeSchema<T[]>(
            `arr<${elem.signature},${length}>`,
            (w, arr) => {
                if (arr.length !== length) {
                    throw new WireError(
                        WireErrorCode.ArityMismatch,
                        `expected fixed array of length ${length}, got ${arr.length}`,
                    );
                }
                for (let i = 0; i < length; i++) {
                    elem.encodeBody(w, arr[i]);
                }
            },
            r => {
                const out: T[] = [];
                for (let i = 0; i < length; i++) {
                    out.push(elem.decodeBody(r));
                }
                return out;
            },
        );
    },

    map<V>(val: WireSchema<V>): WireSchema<Record<string, V>> {
        return makeSchema<Record<string, V>>(
            `map<str,${val.signature}>`,
            (w, obj) => {
                const keys = Object.keys(obj);
                w.writeVarUint(keys.length);
                for (const key of keys) {
                    const k = key;
                    w.writeString(k);
                    val.encodeBody(w, obj[k]);
                }
            },
            r => {
                const count = r.readVarUint();
                const result: Record<string, V> = {};
                for (let i = 0; i < count; i++) {
                    const k = r.readString();
                    Object.defineProperty(result, k, {
                        value: val.decodeBody(r),
                        enumerable: true,
                        writable: true,
                        configurable: true,
                    });
                }
                return result;
            },
        );
    },

    tuple<Elems extends readonly WireSchema<any>[]>(
        ...elems: Elems
    ): WireSchema<{ [K in keyof Elems]: InferWire<Elems[K]> }> {
        const sig = `tup<${elems.map(e => e.signature).join(",")}>`;
        return makeSchema(
            sig,
            (w, tup) => {
                if (tup.length !== elems.length) {
                    throw new WireError(
                        WireErrorCode.ArityMismatch,
                        `expected tuple of ${elems.length} item(s), got ${tup.length}`,
                    );
                }
                for (const [i, elem] of elems.entries()) {
                    elem.encodeBody(w, tup[i]);
                }
            },
            r => {
                const out: unknown[] = [];
                for (const elem of elems) {
                    out.push(elem.decodeBody(r));
                }
                return out as { [K in keyof Elems]: InferWire<Elems[K]> };
            },
        );
    },

    variant<Alts extends readonly [WireSchema<any>, ...WireSchema<any>[]]>(
        ...alts: Alts
    ): WireSchema<WireVariantValue<Alts>> {
        const sig = `var<${alts.map(a => a.signature).join(",")}>`;
        return makeSchema<WireVariantValue<Alts>>(
            sig,
            (w, v) => {
                const alt = alts[v.index];
                if (!alt) {
                    throw new WireError(
                        WireErrorCode.InvalidArgument,
                        `variant index ${v.index} out of range (0..${alts.length - 1})`,
                    );
                }
                w.writeVarUint(v.index);
                alt.encodeBody(w, v.value);
            },
            r => {
                const index = r.readVarUint();
                const alt = alts[index];
                if (!alt) {
                    throw new WireError(WireErrorCode.WireCorrupted, `variant index ${index} out of bounds`);
                }
                return {
                    index,
                    value: alt.decodeBody(r) as InferWire<Alts[number]>,
                };
            },
        );
    },

    struct<Shape extends Record<string, WireSchema<any>>>(shape: Shape): WireSchema<InferStruct<Shape>> {
        interface CompiledField {
            readonly key: string;
            readonly schema: WireSchema<unknown>;
            readonly optionalInner: WireSchema<unknown> | undefined;
            readonly optIndex: number;
        }

        const entries = Object.entries(shape);
        let optCount = 0;
        const fields: CompiledField[] = entries.map(([key, schema]) => {
            const optionalInner = schema.optionalInner;
            const optIndex = optionalInner === undefined
                ? -1
                : optCount++;
            return { key, schema, optionalInner, optIndex };
        });
        const bitmaskBytes = Math.ceil(optCount / 8);
        const sig = `struct{${fields.map(f => `${f.key}:${f.schema.signature};`).join("")}}`;

        return makeSchema<InferStruct<Shape>>(
            sig,
            (w, obj) => {
                const rec = obj as Record<string, unknown>;
                if (bitmaskBytes > 0) {
                    const mask = new Uint8Array(bitmaskBytes);
                    for (const field of fields) {
                        const f = field;
                        if (f.optIndex >= 0) {
                            const val = rec[f.key];
                            if (val !== undefined && val !== null) {
                                mask[f.optIndex >> 3] |= 1 << (f.optIndex & 7);
                            }
                        }
                    }
                    w.writeRawBytes(mask);
                }
                for (const field of fields) {
                    const f = field;
                    const val = rec[f.key];
                    if (f.optionalInner === undefined) {
                        if (val === undefined || val === null) {
                            throw new WireError(
                                WireErrorCode.MissingField,
                                `missing required struct field '${f.key}'`,
                            );
                        }
                        f.schema.encodeBody(w, val);
                    }
                    else {
                        if (val !== undefined && val !== null) {
                            f.optionalInner.encodeBody(w, val);
                        }
                    }
                }
            },
            r => {
                const mask = bitmaskBytes > 0
                    ? r.readRawBytes(bitmaskBytes)
                    : undefined;
                const out: Record<string, unknown> = {};
                for (const field of fields) {
                    const f = field;
                    if (f.optionalInner === undefined) {
                        out[f.key] = f.schema.decodeBody(r);
                    }
                    else {
                        const present = (mask![f.optIndex >> 3] & 1 << (f.optIndex & 7)) !== 0;
                        if (present) {
                            out[f.key] = f.optionalInner.decodeBody(r);
                        }
                    }
                }
                return out as InferStruct<Shape>;
            },
        );
    },
});

export function encodeWire<T>(schema: WireSchema<T>, value: T): Uint8Array {
    const writer = new WireWriter();
    writer.writeHeader(WireFlags.None, schema.hash);
    schema.encodeBody(writer, value);
    return writer.finish();
}

export function encodeWireVoid(): Uint8Array {
    return encodeWire(Wire.void, undefined);
}

export function encodeWireError(code: number, message: string, category = 5): Uint8Array {
    const writer = new WireWriter(WIRE_HEADER_BYTES + 8 + message.length * 2);
    writer.writeHeader(WireFlags.ErrorFrame, 0n);
    writer.writeI32(code);
    writer.writeU8(category & 0xFF);
    writer.writeString(message);
    return writer.finish();
}

const tupleSchemaHashCache = new Map<string, bigint>();
const MAX_TUPLE_SCHEMA_CACHE = 256;

function resolveTupleArgsMeta(schemas: readonly WireSchema<unknown>[]): { sig: string; hash: bigint } {
    const sig = `tup<${schemas.map(s => s.signature).join(",")}>`;
    let hash = tupleSchemaHashCache.get(sig);
    if (hash === undefined) {
        hash = fnv1a64(sig);
        if (tupleSchemaHashCache.size >= MAX_TUPLE_SCHEMA_CACHE) {
            tupleSchemaHashCache.clear();
        }
        tupleSchemaHashCache.set(sig, hash);
    }
    return { sig, hash };
}

export function encodeWireArgs<A extends unknown[]>(
    schemas: { readonly [K in keyof A]: WireSchema<A[K]> },
    ...args: A
): Uint8Array {
    if (args.length !== schemas.length) {
        throw new WireError(
            WireErrorCode.ArityMismatch,
            `expected ${schemas.length} argument(s), got ${args.length}`,
        );
    }
    const { hash } = resolveTupleArgsMeta(schemas);
    const writer = new WireWriter();
    writer.writeHeader(WireFlags.TupleArgs, hash);
    for (const [i, schema] of schemas.entries()) {
        schema.encodeBody(writer, args[i]);
    }
    return writer.finish();
}

export function decodeWireArgs<A extends unknown[]>(
    schemas: { readonly [K in keyof A]: WireSchema<A[K]> },
    frame: Uint8Array,
): A {
    const reader = new WireReader(frame);
    const { flags, schemaHash } = reader.readHeader();
    if ((flags & WireFlags.ErrorFrame) !== 0) {
        const code = reader.readI32();
        const category = reader.readU8();
        const message = reader.readString();
        throw new WireError(code, message, category);
    }
    const { sig: tupleSig, hash: expectedHash } = resolveTupleArgsMeta(schemas);
    if ((flags & WireFlags.TupleArgs) === 0 || schemaHash !== expectedHash) {
        throw new WireError(
            WireErrorCode.SchemaMismatch,
            `CloverWire tuple argument schema mismatch (expected ${tupleSig})`,
        );
    }
    const out: unknown[] = [];
    for (const schema of schemas) {
        out.push(schema.decodeBody(reader));
    }
    if (reader.remaining !== 0) {
        throw new WireError(WireErrorCode.WireCorrupted, "trailing bytes in CloverWire argument frame");
    }
    return out as A;
}

export function decodeWire<T>(schema: WireSchema<T>, frame: Uint8Array): T {
    const reader = new WireReader(frame);
    const { flags, schemaHash } = reader.readHeader();
    if ((flags & WireFlags.ErrorFrame) !== 0) {
        const code = reader.readI32();
        const category = reader.readU8();
        const message = reader.readString();
        throw new WireError(code, message, category);
    }
    if (schemaHash !== schema.hash) {
        throw new WireError(
            WireErrorCode.SchemaMismatch,
            `CloverWire schema hash mismatch for '${schema.signature}'`,
        );
    }
    const value = schema.decodeBody(reader);
    if (reader.remaining !== 0) {
        throw new WireError(WireErrorCode.WireCorrupted, "trailing bytes in CloverWire payload");
    }
    return value;
}
