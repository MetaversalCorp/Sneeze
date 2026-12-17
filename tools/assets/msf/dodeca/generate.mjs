// Builds dodeca.glb: three regular dodecahedrons side by side.
//   node 0  textured triangles (checker)
//   node 1  untextured triangles (flat blue)
//   node 2  the 30 edges as glTF LINES
//
// Run from this directory: node generate.mjs

import { deflateSync } from "node:zlib";
import { writeFileSync } from "node:fs";

const PHI = (1 + Math.sqrt (5)) / 2;
const INV = 1 / PHI;

function vertices ()
{
   const a = [];
   const push = (x, y, z) => a.push ([x, y, z]);
   for (const x of [-1, 1])
      for (const y of [-1, 1])
         for (const z of [-1, 1])
            push (x, y, z);
   for (const y of [-INV, INV])
      for (const z of [-PHI, PHI])
         push (0, y, z);
   for (const x of [-INV, INV])
      for (const y of [-PHI, PHI])
         push (x, y, 0);
   for (const x of [-PHI, PHI])
      for (const z of [-INV, INV])
         push (x, 0, z);
   return a;
}

function sub (a, b) { return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]; }
function dot (a, b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
function cross (a, b)
{
   return [
      a[1] * b[2] - a[2] * b[1],
      a[2] * b[0] - a[0] * b[2],
      a[0] * b[1] - a[1] * b[0],
   ];
}
function len (a) { return Math.hypot (a[0], a[1], a[2]); }
function norm (a)
{
   const d = len (a) || 1;
   return [a[0] / d, a[1] / d, a[2] / d];
}

function edgesOf (v)
{
   let best = Infinity;
   for (let i = 0; i < v.length; i++)
      for (let j = i + 1; j < v.length; j++)
      {
         const d = len (sub (v[i], v[j]));
         if (d > 1e-6 && d < best)
            best = d;
      }
   const neigh = v.map (() => []);
   const pairs = [];
   for (let i = 0; i < v.length; i++)
      for (let j = i + 1; j < v.length; j++)
      {
         if (Math.abs (len (sub (v[i], v[j])) - best) < 1e-4)
         {
            neigh[i].push (j);
            neigh[j].push (i);
            pairs.push ([i, j]);
         }
      }
   return { neigh, pairs };
}

// Walk each face by taking the sharpest outward turn. A convex dodecahedron
// has one pentagon per start edge, visited twice (once each direction).
function facesOf (v, neigh)
{
   const seen = new Set ();
   const faces = [];
   for (let start = 0; start < v.length; start++)
   {
      for (const nxt of neigh[start])
      {
         const face = [start];
         let prev = start;
         let cur = nxt;
         let guard = 0;
         while (cur !== start && guard++ < 8)
         {
            face.push (cur);
            let best = -1;
            let bestScore = -Infinity;
            const inbound = norm (sub (v[cur], v[prev]));
            for (const w of neigh[cur])
            {
               if (w === prev)
                  continue;
               const outbound = norm (sub (v[w], v[cur]));
               const score = dot (cross (inbound, outbound), v[cur]);
               if (score > bestScore)
               {
                  bestScore = score;
                  best = w;
               }
            }
            prev = cur;
            cur = best;
         }
         if (face.length !== 5)
            continue;
         const key = face.slice ().sort ((a, b) => a - b).join (",");
         if (seen.has (key))
            continue;
         seen.add (key);
         const n = cross (sub (v[face[1]], v[face[0]]), sub (v[face[2]], v[face[0]]));
         if (dot (n, v[face[0]]) < 0)
            face.reverse ();
         faces.push (face);
      }
   }
   return faces;
}

function pngChecker (n, c0, c1)
{
   const raw = Buffer.alloc ((n * 4 + 1) * n);
   for (let y = 0; y < n; y++)
   {
      const row = y * (n * 4 + 1);
      raw[row] = 0;
      for (let x = 0; x < n; x++)
      {
         const on = ((x >> 3) ^ (y >> 3)) & 1;
         const c = on ? c1 : c0;
         const o = row + 1 + x * 4;
         raw[o] = c[0];
         raw[o + 1] = c[1];
         raw[o + 2] = c[2];
         raw[o + 3] = 255;
      }
   }
   const z = deflateSync (raw);
   const sig = Buffer.from ([137, 80, 78, 71, 13, 10, 26, 10]);
   const chunk = (type, data) =>
   {
      const out = Buffer.alloc (12 + data.length);
      out.writeUInt32BE (data.length, 0);
      out.write (type, 4, 4, "ascii");
      data.copy (out, 8);
      const crc = crc32 (out.subarray (4, 8 + data.length));
      out.writeUInt32BE (crc >>> 0, 8 + data.length);
      return out;
   };
   const ihdr = Buffer.alloc (13);
   ihdr.writeUInt32BE (n, 0);
   ihdr.writeUInt32BE (n, 4);
   ihdr[8] = 8;
   ihdr[9] = 6;
   return Buffer.concat ([sig, chunk ("IHDR", ihdr), chunk ("IDAT", z), chunk ("IEND", Buffer.alloc (0))]);
}

function crc32 (buf)
{
   let c = ~0;
   for (const b of buf)
   {
      c ^= b;
      for (let k = 0; k < 8; k++)
         c = (c >>> 1) ^ (0xedb88320 & -(c & 1));
   }
   return ~c;
}

function f32 (values)
{
   const b = Buffer.alloc (values.length * 4);
   values.forEach ((v, i) => b.writeFloatLE (v, i * 4));
   return b;
}

function u16 (values)
{
   const b = Buffer.alloc (values.length * 2);
   values.forEach ((v, i) => b.writeUInt16LE (v, i * 2));
   return b;
}

function bounds (flat, stride)
{
   const min = [Infinity, Infinity, Infinity];
   const max = [-Infinity, -Infinity, -Infinity];
   for (let i = 0; i < flat.length; i += stride)
      for (let k = 0; k < stride; k++)
      {
         min[k] = Math.min (min[k], flat[i + k]);
         max[k] = Math.max (max[k], flat[i + k]);
      }
   return { min, max };
}

const v = vertices ();
const { neigh, pairs } = edgesOf (v);
const faces = facesOf (v, neigh);
if (faces.length !== 12 || pairs.length !== 30)
   throw new Error (`expected 12 faces and 30 edges, got ${faces.length} / ${pairs.length}`);

const posT = [];
const nrmT = [];
const uvT = [];
const idxT = [];
for (const face of faces)
{
   const base = posT.length / 3;
   const n = norm (cross (sub (v[face[1]], v[face[0]]), sub (v[face[2]], v[face[0]])));
   face.forEach ((vi, k) =>
   {
      posT.push (...v[vi]);
      nrmT.push (...n);
      const ang = -Math.PI / 2 + k * (2 * Math.PI / 5);
      uvT.push (0.5 + 0.42 * Math.cos (ang), 0.5 + 0.42 * Math.sin (ang));
   });
   idxT.push (base, base + 1, base + 2, base, base + 2, base + 3, base, base + 3, base + 4);
}

const posU = [];
const nrmU = [];
const idxU = [];
for (const face of faces)
{
   const base = posU.length / 3;
   const n = norm (cross (sub (v[face[1]], v[face[0]]), sub (v[face[2]], v[face[0]])));
   for (const vi of face)
   {
      posU.push (...v[vi]);
      nrmU.push (...n);
   }
   idxU.push (base, base + 1, base + 2, base, base + 2, base + 3, base, base + 3, base + 4);
}

const posL = [];
for (const p of v)
   posL.push (...p);
const idxL = [];
for (const [a, b] of pairs)
   idxL.push (a, b);

const png = pngChecker (64, [20, 30, 50], [240, 170, 40]);

const parts = [
   f32 (posT), f32 (nrmT), f32 (uvT), u16 (idxT),
   f32 (posU), f32 (nrmU), u16 (idxU),
   f32 (posL), u16 (idxL),
   png,
];
let offset = 0;
const views = parts.map ((buf) =>
{
   const align = (offset + 3) & ~3;
   const pad = align - offset;
   offset = align;
   const view = { byteOffset: offset, byteLength: buf.length, pad };
   offset += buf.length;
   return view;
});
const bin = Buffer.alloc (offset);
let cursor = 0;
parts.forEach ((buf, i) =>
{
   cursor += views[i].pad;
   buf.copy (bin, cursor);
   cursor += buf.length;
});

function accessor (bufferView, count, type, componentType, min, max)
{
   const a = { bufferView, componentType, count, type };
   if (min)
      a.min = min;
   if (max)
      a.max = max;
   return a;
}

const bT = bounds (posT, 3);
const bU = bounds (posU, 3);
const bL = bounds (posL, 3);

const gltf = {
   asset: { version: "2.0", generator: "dodeca/generate.mjs" },
   scene: 0,
   scenes: [{ nodes: [0, 1, 2] }],
   nodes: [
      { name: "Textured", mesh: 0, translation: [0, -4.5, 0] },
      { name: "Untextured", mesh: 1, translation: [0, 0, 0] },
      { name: "Lines", mesh: 2, translation: [0, 4.5, 0] },
   ],
   meshes: [
      { name: "Textured", primitives: [{ attributes: { POSITION: 0, NORMAL: 1, TEXCOORD_0: 2 }, indices: 3, material: 0 }] },
      { name: "Untextured", primitives: [{ attributes: { POSITION: 4, NORMAL: 5 }, indices: 6, material: 1 }] },
      { name: "Lines", primitives: [{ attributes: { POSITION: 7 }, indices: 8, material: 2, mode: 1 }] },
   ],
   materials: [
      {
         name: "Checker",
         pbrMetallicRoughness: {
            baseColorFactor: [1, 1, 1, 1],
            metallicFactor: 0,
            roughnessFactor: 0.7,
            baseColorTexture: { index: 0 },
         },
      },
      {
         name: "Blue",
         pbrMetallicRoughness: {
            baseColorFactor: [0.2, 0.45, 0.9, 1],
            metallicFactor: 0,
            roughnessFactor: 0.45,
         },
      },
      {
         name: "Edge",
         pbrMetallicRoughness: { baseColorFactor: [1, 0.72, 0.1, 1], metallicFactor: 0, roughnessFactor: 1 },
         extensions: { KHR_materials_unlit: {} },
      },
   ],
   extensionsUsed: ["KHR_materials_unlit"],
   textures: [{ sampler: 0, source: 0 }],
   samplers: [{ magFilter: 9729, minFilter: 9729, wrapS: 10497, wrapT: 10497 }],
   images: [{ mimeType: "image/png", bufferView: 9 }],
   accessors: [
      accessor (0, posT.length / 3, "VEC3", 5126, bT.min, bT.max),
      accessor (1, nrmT.length / 3, "VEC3", 5126),
      accessor (2, uvT.length / 2, "VEC2", 5126),
      accessor (3, idxT.length, "SCALAR", 5123),
      accessor (4, posU.length / 3, "VEC3", 5126, bU.min, bU.max),
      accessor (5, nrmU.length / 3, "VEC3", 5126),
      accessor (6, idxU.length, "SCALAR", 5123),
      accessor (7, posL.length / 3, "VEC3", 5126, bL.min, bL.max),
      accessor (8, idxL.length, "SCALAR", 5123),
   ],
   bufferViews: views.map ((view, i) =>
   {
      const o = { buffer: 0, byteOffset: view.byteOffset, byteLength: view.byteLength };
      if (i === 3 || i === 6 || i === 8)
         o.target = 34963;
      else if (i !== 9)
         o.target = 34962;
      return o;
   }),
   buffers: [{ byteLength: bin.length }],
};

const json = Buffer.from (JSON.stringify (gltf));
const jsonPad = Buffer.alloc ((4 - (json.length % 4)) % 4, 0x20);
const binPad = Buffer.alloc ((4 - (bin.length % 4)) % 4, 0);
const total = 12 + 8 + json.length + jsonPad.length + 8 + bin.length + binPad.length;
const glb = Buffer.alloc (total);
let w = 0;
glb.writeUInt32LE (0x46546c67, w); w += 4;
glb.writeUInt32LE (2, w); w += 4;
glb.writeUInt32LE (total, w); w += 4;
glb.writeUInt32LE (json.length + jsonPad.length, w); w += 4;
glb.writeUInt32LE (0x4e4f534a, w); w += 4;
json.copy (glb, w); w += json.length;
jsonPad.copy (glb, w); w += jsonPad.length;
glb.writeUInt32LE (bin.length + binPad.length, w); w += 4;
glb.writeUInt32LE (0x004e4942, w); w += 4;
bin.copy (glb, w); w += bin.length;
binPad.copy (glb, w);

writeFileSync (new URL ("./dodeca.glb", import.meta.url), glb);
console.log (`dodeca.glb ${glb.length} bytes, faces ${faces.length}, edges ${pairs.length}, tris ${idxT.length / 3}`);
