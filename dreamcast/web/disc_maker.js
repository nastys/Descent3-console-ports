/*
 * Descent 3
 * Copyright (C) 2024 Descent Developers
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

// What make_disc.sh and its tools do, for a web page (see disc_maker.html). It runs in the page and in its workers. Files are
// Blobs, so that a disc image can be described without reading it into memory.

const SECTOR = 2048;
const latin1 = new TextDecoder('latin1');

async function readBytes(blob, start = 0, end = blob.size) {
  const data = new Uint8Array(await blob.slice(start, end).arrayBuffer());
  if (data.length !== end - start) throw new Error('A file is shorter than it should be.');
  return data;
}
const viewOf = (a) => new DataView(a.buffer, a.byteOffset, a.byteLength);

// ---- HOG files

async function readHog(blob) {
  const head = await readBytes(blob, 0, Math.min(68, blob.size));
  if (head.length < 68 || latin1.decode(head.subarray(0, 4)) !== 'HOG2') throw new Error('is not a Descent 3 data file');
  const count = viewOf(head).getUint32(4, true);
  let offset = viewOf(head).getUint32(8, true);
  if (68 + count * 48 > blob.size) throw new Error('is damaged or incomplete');
  const table = await readBytes(blob, 68, 68 + count * 48), view = viewOf(table), files = [];
  for (let i = 0; i < count; i++) {
    const at = i * 48;
    let end = at;
    while (end < at + 36 && table[end]) end++;
    const size = view.getUint32(at + 40, true);
    files.push({ name: latin1.decode(table.subarray(at, end)), offset, size });
    offset += size;
  }
  if (offset > blob.size) throw new Error('is damaged or incomplete');
  return files;
}

function writeHog(files) { // Map from name to Blob
  const names = [...files.keys()].sort((a, b) => (a = a.toLowerCase(), b = b.toLowerCase(), a < b ? -1 : a > b ? 1 : 0)); // for the search
  const head = new Uint8Array(68 + names.length * 48), view = viewOf(head);
  head.set([0x48, 0x4F, 0x47, 0x32]); // HOG2
  view.setUint32(4, names.length, true);
  view.setUint32(8, head.length, true);
  head.fill(255, 12, 68);
  names.forEach((name, i) => {
    for (let c = 0; c < name.length; c++) head[68 + i * 48 + c] = name.charCodeAt(c);
    view.setUint32(68 + i * 48 + 40, files.get(name).size, true);
  });
  return new Blob([head, ...names.map((n) => files.get(n))]);
}

// ---- The demo, from its installers for Windows (Demo 2) and Linux. See demo_data.py.

const DEMO_SIZE = 53956800; // of d3demo.hog, which is the same in both

async function inflate(blob, format) {
  return new Uint8Array(await new Response(blob.stream().pipeThrough(new DecompressionStream(format))).arrayBuffer());
}

// One file of a ZIP archive, which can have a program in front of it
async function unzip(blob, wanted) {
  const tail = await readBytes(blob, Math.max(0, blob.size - 66000));
  let end = tail.length - 22;
  while (end >= 0 && !(tail[end] === 0x50 && tail[end + 1] === 0x4B && tail[end + 2] === 5 && tail[end + 3] === 6)) end--;
  if (end < 0) return null;
  const e = viewOf(tail), size = e.getUint32(end + 12, true), listAt = blob.size - tail.length + end - size;
  const base = listAt - e.getUint32(end + 16, true);
  if (listAt < 0 || base < 0) return null;
  const list = await readBytes(blob, listAt, listAt + size), v = viewOf(list);
  for (let at = 0; at + 46 <= size && v.getUint32(at, true) === 0x02014B50;) {
    const nameSize = v.getUint16(at + 28, true);
    if (latin1.decode(list.subarray(at + 46, at + 46 + nameSize)).toLowerCase() === wanted) {
      const method = v.getUint16(at + 10, true), packed = v.getUint32(at + 20, true), from = base + v.getUint32(at + 42, true);
      const local = viewOf(await readBytes(blob, from, from + 30)), data = from + 30 + local.getUint16(26, true) + local.getUint16(28, true);
      const part = blob.slice(data, data + packed);
      return method === 8 ? inflate(part, 'deflate-raw') : readBytes(part);
    }
    at += 46 + nameSize + v.getUint16(at + 30, true) + v.getUint16(at + 32, true);
  }
  return null;
}

// InstallShield's cabinets of the time have all files one after another, in parts which are compressed on their own
async function findInCabinet(cab, size, progress) {
  const parts = [], view = viewOf(cab);
  let at = 0x200, total = 0, first = -1;
  while (at + 2 < cab.length && (first < 0 || total < first + size)) {
    const jobs = [];
    for (let i = 0; i < 64 && at + 2 < cab.length; i++) {
      const packed = view.getUint16(at, true);
      jobs.push(inflate(new Blob([cab.subarray(at + 2, at + 2 + packed)]), 'deflate-raw'));
      at += 2 + packed;
    }
    for (const part of await Promise.all(jobs)) {
      if (first < 0) {
        for (let i = 0; i + 4 <= part.length && first < 0; i++)
          if (part[i] === 0x48 && part[i + 1] === 0x4F && part[i + 2] === 0x47 && part[i + 3] === 0x32) first = total + i;
      }
      parts.push(part);
      total += part.length;
    }
    progress(at / cab.length);
  }
  return first < 0 ? null : new Blob(parts).slice(first, first + size);
}

async function untar(data, wanted) {
  const found = new Map();
  for (let at = 0; at + 512 <= data.length && data[at];) {
    const text = (from, size) => latin1.decode(data.subarray(at + from, at + from + size)).split('\0')[0];
    const size = parseInt(text(124, 12), 8) || 0, name = text(0, 100).split('/').at(-1);
    if (wanted.includes(name) && !found.has(name)) found.set(name, data.subarray(at + 512, at + 512 + size));
    at += 512 + Math.ceil(size / 512) * 512;
  }
  return found;
}

// Returns a map with d3demo.hog, and what else there is, or null if this isn't one of the installers
async function unpackDemo(blob, progress) {
  const start = await readBytes(blob, 0, Math.min(blob.size, 16384));
  if (start[0] === 0x4D && start[1] === 0x5A) { // a program for Windows
    const cab = await unzip(blob, 'data1.cab');
    if (!cab || latin1.decode(cab.subarray(0, 4)) !== 'ISc(') return null;
    let hog = null;
    try {
      hog = await findInCabinet(cab, DEMO_SIZE, progress);
      if (hog && !await isDemo(hog)) hog = null;
    } catch {} // the first demo
    if (!hog) throw new Error('is another demo. This needs Demo 2');
    return new Map([['d3demo.hog', hog]]);
  }
  const lines = /^#! ?\/bin\/sh\nskip=(\d+)\n/.exec(latin1.decode(start));
  if (!lines) return null;
  let at = 0;
  for (let n = lines[1] - 1; n > 0 && at < start.length; at++) if (start[at] === 10) n--;
  const tar = await inflate(blob.slice(at), 'gzip');
  const found = await untar(tar, ['d3demo.hog', 'extra13.hog', 'ppics.hog']);
  for (const [name, data] of found) found.set(name, new Blob([await inflate(new Blob([data]), 'gzip')]));
  return found.has('d3demo.hog') && await isDemo(found.get('d3demo.hog')) ? found : null;
}

async function isDemo(hog) {
  if (hog.size !== DEMO_SIZE) return false;
  const names = (await readHog(hog)).map((f) => f.name.toLowerCase());
  return names.includes('demomenu.ogf') && names.includes('level1.d3l');
}

const DEMO_MISSION = `NAME                    Demo
NUMLEVELS               1
SINGLE                  YES

LEVEL                   1
BRIEFING                Level1.brf
SCORE                   Level1.omf
MINE                    level1.d3l
PROGRESS                l1load.ogf

BRANCH                  1
`.replaceAll('\n', '\r\n');

// Gives the demo's files the names of the retail game, which the program looks for. changes are the files in
// scripts/data/demohog.
async function arrangeDemo(files, changes) {
  const hog = files.get('d3demo.hog'), list = await readHog(hog);
  const part = (name) => { const f = list.find((x) => x.name.toLowerCase() === name); return hog.slice(f.offset, f.offset + f.size); };
  const out = new Map([['d3.hog', hog]]);
  out.set('extra.hog', writeHog(new Map([['mainmenu.ogf', part('demomenu.ogf')], ...changes])));
  for (const name of ['extra13.hog', 'ppics.hog']) if (files.has(name)) out.set(name, files.get(name));
  out.set('missions/demo.mn3', writeHog(new Map([['demo.msn', new Blob([DEMO_MISSION])], ['level1.d3l', part('level1.d3l')]])));
  return out;
}

// Compresses in the format which Unpack() in hog_io.cpp describes. See hog_index.py.
function packChunk(data) {
  const out = [], last = new Map(), n = data.length;
  const lengthBytes = (v) => {
    if (v < 15) return;
    for (v -= 15; v >= 255; v -= 255) out.push(255);
    out.push(v);
  };
  let pos = 0, literals = 0;
  while (pos + 4 <= n) {
    const key = data[pos] | data[pos + 1] << 8 | data[pos + 2] << 16 | data[pos + 3] << 24;
    const match = last.get(key);
    last.set(key, pos);
    if (match === undefined) {
      pos++;
      continue;
    }
    let length = 4;
    while (pos + length < n && data[match + length] === data[pos + length]) length++;
    const count = pos - literals, distance = pos - match;
    out.push(Math.min(count, 15) << 4 | Math.min(length - 4, 15));
    lengthBytes(count);
    for (let i = literals; i < pos; i++) out.push(data[i]);
    out.push(distance & 255, distance >> 8);
    lengthBytes(length - 4);
    literals = pos += length;
  }
  const count = n - literals;
  if (count) {
    out.push(Math.min(count, 15) << 4);
    lengthBytes(count);
    for (let i = literals; i < n; i++) out.push(data[i]);
  }
  return Uint8Array.from(out);
}

// The .idx file: the first bytes of every file in a HOG file, and its tables of objects in compressed form
async function makeIndex(blob) {
  const HEAD = 96, CHUNK = 32768, files = await readHog(blob), count = files.length;
  const main = new Uint8Array(16 + count * (4 + 1 + HEAD) + 4), view = viewOf(main), packed = [];
  main.set([0x48, 0x49, 0x44, 0x58]); // HIDX
  view.setUint32(4, blob.size, true);
  view.setUint32(8, count, true);
  view.setUint32(12, HEAD, true);
  // One read for many files, as each one takes a moment
  let block = new Uint8Array(0), blockAt = 0;
  for (let i = 0; i < count; i++) {
    const { name, offset, size } = files[i], known = Math.min(size, HEAD);
    if (offset < blockAt || offset + known > blockAt + block.length) {
      blockAt = offset;
      block = await readBytes(blob, offset, Math.min(blob.size, offset + (1 << 20)));
    }
    view.setUint32(16 + i * 4, offset, true);
    main[16 + count * 4 + i] = known;
    main.set(block.subarray(offset - blockAt, offset - blockAt + known), 16 + count * 5 + i * HEAD);
    if (/\.gam$/i.test(name) && size) {
      const data = await readBytes(blob, offset, offset + size), chunks = [];
      for (let at = 0; at < size; at += CHUNK) chunks.push(packChunk(data.subarray(at, at + CHUNK)));
      const head = new Uint32Array(3 + chunks.length); // all browsers are little endian
      head[0] = offset;
      head[1] = size;
      chunks.forEach((c, k) => { head[3 + k] = head[2 + k] + c.length; });
      packed.push(head, ...chunks);
    }
  }
  view.setUint32(main.length - 4, files.filter((f) => /\.gam$/i.test(f.name) && f.size).length, true);
  return new Blob([main, ...packed]);
}

// ---- Compressed textures. This gives the same bytes as vq_tool.cpp and vq_encode.cpp, which explain it.

const DIMS = 16, PASSES = 12, MAX_ERROR = 170;
const f32 = Math.fround;
const levelOffset = (size) => size === 1 ? 0 : 1 + (size * size / 4 - 1) / 3;
const codesSize = (size) => levelOffset(size) + size * size / 4;

function vqKey(name, fileSize, offset) {
  let hash = 2166136261;
  const add = (v) => { hash = Math.imul(hash ^ v, 16777619); };
  for (let i = 0; i < name.length; i++) {
    const c = name.charCodeAt(i);
    add(c >= 65 && c <= 90 ? c + 32 : c);
  }
  for (const v of [fileSize, offset]) for (let i = 0; i < 4; i++) add(v >>> i * 8 & 255);
  return hash >>> 0;
}

function readPicture(d, at) {
  if (at + 3 > d.length || d[at + 1]) return null;
  const type = d[at + 2], idSize = d[at];
  if (type !== 121 && type !== 122 && type !== 123) return null;
  let pos = at + 3, name = '';
  while (pos < d.length && d[pos]) name += String.fromCharCode(d[pos++]);
  pos++;
  if (pos + 16 + idSize > d.length) return null;
  const levels = Math.max(d[pos++], 1);
  pos += 9;
  const w = d[pos] | d[pos + 1] << 8, h = d[pos + 2] | d[pos + 3] << 8;
  pos += 6 + idSize;
  if (w > 2048 || h > 2048 || w < 1 || h < 1) return null;
  const pixels = [];
  for (let m = 0; m < levels; m++) {
    const total = Math.max(w >> m, 1) * Math.max(h >> m, 1), out = new Uint16Array(total);
    for (let n = 0; n < total;) {
      if (pos + 3 > d.length) return null;
      const command = d[pos], run = Math.max(command, 1);
      let c = d[pos + 1] | d[pos + 2] << 8;
      pos += 3;
      if (type === 123) c = c === 0x07E0 ? 0 : 0x8000 | c >> 11 << 10 | (c >> 6 & 31) << 5 | c & 31;
      if (command === 1 || command > 250 || n + run > total) return null;
      out.fill(c, n, n += run);
    }
    if (m < 9) pixels.push(out);
  }
  return { w, h, levels, is4444: type === 121, name, pixels, end: pos };
}

function makeLevel(src, size, is4444) {
  const dest = new Uint16Array(size * size / 4);
  let to = 0;
  for (let y = 0; y < size; y += 2) {
    for (let x = 0; x < size; x += 2) {
      const at = y * size + x;
      let r = 0, g = 0, b = 0, a = 0;
      for (const p of [src[at], src[at + 1], src[at + size], src[at + size + 1]]) {
        if (is4444) {
          a += p >> 12, r += p >> 8 & 15, g += p >> 4 & 15, b += p & 15;
        } else if (p & 0x8000) {
          r += p >> 10 & 31, g += p >> 5 & 31, b += p & 31;
        } else {
          a++;
        }
      }
      dest[to++] = is4444 ? a >> 2 << 12 | r >> 2 << 8 | g >> 2 << 4 | b >> 2 : a > 2 ? 0 : 0x8000 | r >> 2 << 10 | g >> 2 << 5 | b >> 2;
    }
  }
  return dest;
}

function spread(v) {
  v = (v | v << 8) & 0x00FF00FF;
  v = (v | v << 4) & 0x0F0F0F0F;
  v = (v | v << 2) & 0x33333333;
  return (v | v << 1) & 0x55555555;
}

function vqCompress(levels, size, is4444, fileMips) {
  const count = codesSize(size) - 1, inLargest = size * size / 4;
  const blocks = new Uint8Array(count * DIMS), codeOf = new Uint16Array(count);
  let hasAlpha = false;
  const readTexel = (p, at) => {
    if (is4444) {
      blocks[at] = p >> 8 & 15, blocks[at + 1] = p >> 4 & 15, blocks[at + 2] = p & 15, blocks[at + 3] = p >> 12;
    } else if (p & 0x8000) {
      blocks[at] = p >> 10 & 31, blocks[at + 1] = p >> 5 & 31, blocks[at + 2] = p & 31, blocks[at + 3] = 31;
    }
  };
  for (let s = size, level = 0; s >= 2; s /= 2, level++) {
    const first = levelOffset(s) - 1, src = levels[level];
    for (let y = 0; y < s / 2; y++) {
      for (let x = 0; x < s / 2; x++) {
        const p = y * 2 * s + x * 2, c = (first + (spread(x) << 1 | spread(y))) * DIMS;
        readTexel(src[p], c);
        readTexel(src[p + s], c + 4);
        readTexel(src[p + 1], c + 8);
        readTexel(src[p + s + 1], c + 12);
        if (s === size && !(src[p] & src[p + 1] & src[p + s] & src[p + s + 1] & 0x8000)) hasAlpha = true;
      }
    }
  }
  const weight = new Int32Array(DIMS);
  for (let d = 0; d < DIMS; d++) weight[d] = (d & 3) === 3 ? (is4444 ? 4 : 60) : [3, 6, 1][d & 3];

  // Split the group with the largest error until there are enough
  const measure = (members) => {
    const sum = new Float64Array(DIMS), squares = new Float64Array(DIMS), scale = f32(1 / members.length);
    for (const m of members) {
      for (let d = 0, at = m * DIMS; d < DIMS; d++, at++) {
        const v = blocks[at];
        sum[d] += v;
        squares[d] += v * v;
      }
    }
    const cl = { members, error: 0, axis: 0, middle: 0 };
    let most = -1;
    for (let d = 0; d < DIMS; d++) {
      const s = f32(sum[d]), mean = f32(s * scale);
      const error = f32(f32(f32(squares[d]) - f32(mean * s)) * weight[d]);
      cl.error = f32(cl.error + error);
      if (error > most) most = error, cl.axis = d, cl.middle = mean;
    }
    return cl;
  };
  const maxCodes = size >= 128 ? 256 : size >= 64 ? 128 : 48;
  const clusters = [measure(Array.from({ length: count }, (_, i) => i))];
  while (clusters.length < maxCodes) {
    let worst = 0;
    for (let i = 1; i < clusters.length; i++) if (clusters[i].error > clusters[worst].error) worst = i;
    const { members, error, axis, middle } = clusters[worst];
    if (error <= f32(0.01)) break;
    const low = [], high = [];
    for (const m of members) (blocks[m * DIMS + axis] <= middle ? low : high).push(m);
    if (!low.length || !high.length) break;
    clusters[worst] = measure(low);
    clusters.push(measure(high));
  }
  const codes = clusters.length;
  clusters.forEach((cl, i) => { for (const m of cl.members) codeOf[m] = i; });

  const book = new Uint8Array(codes * DIMS), sums = new Uint32Array(codes * DIMS), members = new Uint32Array(codes);
  const average = () => {
    sums.fill(0);
    members.fill(0);
    for (let i = 0, from = 0; i < count; i++) {
      members[codeOf[i]]++;
      for (let d = 0, to = codeOf[i] * DIMS; d < DIMS; d++) sums[to++] += blocks[from++];
    }
    for (let k = 0; k < codes; k++) {
      const n = members[k];
      if (!n) continue;
      for (let t = k * DIMS; t < (k + 1) * DIMS; t += 4) {
        if (is4444) {
          for (let d = t; d < t + 4; d++) book[d] = (sums[d] + (n >> 1)) / n | 0;
        } else {
          const there = sums[t + 3] / 31 | 0, visible = there * 2 >= n;
          for (let d = t; d < t + 3; d++) book[d] = visible ? (sums[d] + (there >> 1)) / there | 0 : 0;
          book[t + 3] = visible ? 31 : 0;
        }
      }
    }
  };
  // Squares of differences times weight, looked up by difference + 31. Most codes are ruled out by the first texel.
  const [red, green, blue, alpha] = [0, 1, 2, 3].map((d) => Int32Array.from({ length: 63 }, (_, i) => (i - 31) ** 2 * weight[d]));
  average();
  for (let pass = 0; pass < PASSES; pass++) {
    let changed = 0, farthest = 0, farthestDistance = 0;
    for (let i = 0; i < count; i++) {
      const at = i * DIMS, r0 = blocks[at] + 31, g0 = blocks[at + 1] + 31, b0 = blocks[at + 2] + 31, a0 = blocks[at + 3] + 31;
      const r1 = blocks[at + 4] + 31, g1 = blocks[at + 5] + 31, b1 = blocks[at + 6] + 31, a1 = blocks[at + 7] + 31;
      const r2 = blocks[at + 8] + 31, g2 = blocks[at + 9] + 31, b2 = blocks[at + 10] + 31, a2 = blocks[at + 11] + 31;
      const r3 = blocks[at + 12] + 31, g3 = blocks[at + 13] + 31, b3 = blocks[at + 14] + 31, a3 = blocks[at + 15] + 31;
      let best = codeOf[i], bestDistance = 1 << 30;
      for (let k = -1; k < codes && bestDistance; k++) { // the one it has comes first, as another must be better than that
        const c = (k < 0 ? codeOf[i] : k) * DIMS;
        let d = red[r0 - book[c]] + green[g0 - book[c + 1]] + blue[b0 - book[c + 2]] + alpha[a0 - book[c + 3]];
        if (d >= bestDistance) continue;
        d += red[r1 - book[c + 4]] + green[g1 - book[c + 5]] + blue[b1 - book[c + 6]] + alpha[a1 - book[c + 7]];
        if (d >= bestDistance) continue;
        d += red[r2 - book[c + 8]] + green[g2 - book[c + 9]] + blue[b2 - book[c + 10]] + alpha[a2 - book[c + 11]];
        if (d >= bestDistance) continue;
        d += red[r3 - book[c + 12]] + green[g3 - book[c + 13]] + blue[b3 - book[c + 14]] + alpha[a3 - book[c + 15]];
        if (d < bestDistance) bestDistance = d, best = c / DIMS;
      }
      if (best !== codeOf[i]) changed++;
      codeOf[i] = best;
      if (bestDistance > farthestDistance) farthestDistance = bestDistance, farthest = i;
    }
    if (pass === PASSES - 1 || !changed) break;
    average();
    for (let k = 0; k < codes; k++) {
      if (!members[k] && farthestDistance) {
        book.set(blocks.subarray(farthest * DIMS, (farthest + 1) * DIMS), k * DIMS);
        break;
      }
    }
  }

  const out = new Uint8Array(8 + codes * 8 + codesSize(size) + 7 & ~7), view = viewOf(out);
  view.setUint16(0, size, true);
  view.setUint16(2, codes, true);
  view.setUint16(4, fileMips ? 1 : 0, true);
  view.setUint16(6, (is4444 ? 1 : 0) | (hasAlpha ? 2 : 0), true);
  for (let i = 0; i < codes * 4; i++) {
    const [r, g, b, a] = book.subarray(i * 4, i * 4 + 4);
    view.setUint16(8 + i * 2, is4444 ? a << 12 | r << 8 | g << 4 | b : a ? 0x8000 | r << 10 | g << 5 | b : 0, true);
  }
  const to = 8 + codes * 8, scale = is4444 ? 17 : f32(255 / 31);
  let error = 0;
  out[to] = codeOf[0];
  for (let i = 0; i < count; i++) {
    out[to + 1 + i] = codeOf[i];
    if (i < count - inLargest) continue;
    for (let d = 0; d < DIMS; d++) {
      if ((d & 3) === 3 && !is4444) continue;
      const e = f32((blocks[i * DIMS + d] - book[codeOf[i] * DIMS + d]) * scale);
      error = f32(error + f32(e * e));
    }
  }
  return { data: out, error: f32(error / (inLargest * (is4444 ? 16 : 12))) };
}

function vqConvert(file, at, p) {
  const key = vqKey(file.name, file.size, at), size = p.w;
  if (p.w !== p.h || size < 32 || size > 256 || size & size - 1) return { key, data: null };
  const levels = [];
  for (let s = size, n = 0; s >= 1; s /= 2, n++)
    levels.push(n === 0 || p.levels > 1 && n < p.levels && n < 9 ? p.pixels[n] : makeLevel(levels[n - 1], s * 2, p.is4444));
  const { data, error } = vqCompress(levels, size, p.is4444, p.levels > 1);
  return { key, data: error > MAX_ERROR ? null : data };
}

// All textures of one file in a HOG file
function vqFile(file, d) {
  const results = [];
  if (/\.oaf$/i.test(file.name)) {
    if (d.length < 18) return results;
    let at = d[0] === 127 ? 7 : 17;
    for (let i = d[0] === 127 ? d[2] : d[0]; i > 0; i--) {
      const p = readPicture(d, at);
      if (!p) break;
      results.push(vqConvert(file, at, p));
      at = p.end;
    }
    return results;
  }
  const p = readPicture(d, 0);
  if (p && p.name.toLowerCase() === file.name.toLowerCase()) results.push(vqConvert(file, 0, p));
  return results;
}

// Groups the pictures of a HOG file into parts that workers can do
async function vqJobs(blob) {
  const jobs = [];
  let job = null;
  for (const f of await readHog(blob)) {
    if (!/\.(ogf|oaf)$/i.test(f.name)) continue;
    if (!job || job.bytes > 1 << 20) jobs.push(job = { blob, files: [], bytes: 0 });
    job.files.push(f);
    job.bytes += f.size;
  }
  return jobs;
}

async function vqRun({ blob, files }) {
  const results = [];
  for (const f of files) results.push(...vqFile(f, await readBytes(blob, f.offset, f.offset + f.size)));
  return results;
}

// The .vq file, from the results in the order of the jobs
function vqJoin(results) {
  const table = new Map(), parts = [];
  let offset = 16;
  for (const { key, data } of results) {
    if (table.has(key)) {
      table.set(key, 0); // two with one key, so neither can be used
      continue;
    }
    table.set(key, data ? offset : 0);
    if (data) parts.push(data), offset += data.length;
  }
  const entries = new Uint32Array([...table].sort((a, b) => a[0] - b[0]).flat());
  const header = new Uint32Array([0x31515644, table.size, offset, 0]); // DVQ1
  return new Blob([header, ...parts, entries]);
}

// ---- The program on a CD-R, which the console unscrambles. After Marcus Comstedt's scramble, http://mc.pp.se/dc/

function scramble(data) {
  const out = new Uint8Array(data.length);
  let seed = data.length & 0xFFFF, from = 0, to = 0, left = data.length;
  for (let chunk = 2048 * 1024; chunk >= 32; chunk >>= 1) {
    for (; left >= chunk; left -= chunk, from += chunk) {
      const order = Uint32Array.from({ length: chunk / 32 }, (_, i) => i);
      for (let i = order.length - 1; i >= 0; i--) {
        seed = seed * 2109 + 9273 & 0x7FFF;
        const x = Math.floor((seed + 0xC000 & 0xFFFF) * i / 65536), t = order[i];
        order[i] = order[x];
        order[x] = t;
        out.set(data.subarray(from + order[i] * 32, from + order[i] * 32 + 32), to);
        to += 32;
      }
    }
  }
  out.set(data.subarray(from), to);
  return out;
}

// ---- The file system: ISO 9660 with Joliet names

// files: [{path, blob}] in the order they get on the disc. Returns {sectors, parts, files}, where parts are blobs with the
// sector they start at, and everything between them is zero.
function layOut({ files, ipBin, start, padding = 0, date = new Date() }) {
  const root = { name: '', dirs: new Map(), files: [] }, dirs = [root];
  root.parent = root;
  for (const f of files) {
    const names = f.path.split('/');
    let dir = root;
    for (const name of names.slice(0, -1)) {
      if (!dir.dirs.has(name)) {
        const made = { name, dirs: new Map(), files: [], parent: dir };
        dir.dirs.set(name, made);
        dirs.push(made);
      }
      dir = dir.dirs.get(name);
    }
    dir.files.push({ name: names.at(-1), blob: f.blob, path: f.path });
  }
  const both = (dv, at, v) => { dv.setUint32(at, v, true); dv.setUint32(at + 4, v, false); };
  const both16 = (dv, at, v) => { dv.setUint16(at, v, true); dv.setUint16(at + 2, v, false); };
  const stamp = [date.getUTCFullYear() - 1900, date.getUTCMonth() + 1, date.getUTCDate(), date.getUTCHours(), date.getUTCMinutes(),
    date.getUTCSeconds(), 0];
  const ascii = (s) => Uint8Array.from(s, (c) => c.charCodeAt(0));
  const ucs2 = (s) => { const a = new Uint8Array(s.length * 2); for (let i = 0; i < s.length; i++) a[i * 2] = s.charCodeAt(i) >> 8, a[i * 2 + 1] = s.charCodeAt(i); return a; };
  const compare = (a, b) => { for (let i = 0; i < Math.min(a.length, b.length); i++) if (a[i] !== b[i]) return a[i] - b[i]; return a.length - b.length; };

  // Names, once for each of the two trees
  const trees = ['iso', 'joliet'];
  for (const dir of dirs) {
    const used = new Set();
    dir.all = [...dir.dirs.values(), ...dir.files];
    for (const e of dir.all) {
      const upper = e.name.toUpperCase().replace(/[^A-Z0-9_.]/g, '_'), dot = e.dirs ? -1 : upper.lastIndexOf('.');
      const base = (dot < 0 ? upper : upper.slice(0, dot)).replaceAll('.', '_'), ext = dot < 0 ? '' : upper.slice(dot);
      let name, n = 0;
      do {
        const tail = (n ? '_' + n : '') + ext;
        name = base.slice(0, 30 - tail.length) + tail;
        n++;
      } while (used.has(name));
      used.add(name);
      e.iso = ascii(e.dirs ? name : name + ';1');
      e.sort = ascii(e.dirs ? name.padEnd(31) : name.slice(0, name.length - ext.length).padEnd(31) + ext);
      e.joliet = ucs2(e.name);
    }
    dir.order = { iso: [...dir.all].sort((a, b) => compare(a.sort, b.sort)), joliet: [...dir.all].sort((a, b) => compare(a.joliet, b.joliet)) };
  }
  const recordSize = (id) => 33 + id.length + (id.length + 1) % 2;
  const placeRecords = (dir, tree, put) => {
    let at = 0;
    const add = (id, e) => {
      const size = recordSize(id);
      if (at % SECTOR + size > SECTOR) at = Math.ceil(at / SECTOR) * SECTOR;
      put?.(at, size, id, e);
      at += size;
    };
    add(new Uint8Array([0]), dir);
    add(new Uint8Array([1]), dir.parent);
    for (const e of dir.order[tree]) add(e[tree], e);
    return Math.ceil(at / SECTOR);
  };
  const walk = (tree) => { // the order of the path table: by depth, then parent, then name
    const list = [root];
    for (let i = 0; i < list.length; i++) list.push(...list[i].order[tree].filter((e) => e.dirs));
    return list;
  };

  let next = 19;
  const parts = [{ at: 0, blob: new Blob([ipBin]) }], tables = {};
  for (const tree of trees) {
    const list = walk(tree);
    const bytes = list.reduce((n, d) => n + 8 + Math.max(d === root ? 1 : d[tree].length + d[tree].length % 2, 0) + (d === root ? 1 : 0), 0);
    const sectors = Math.ceil(bytes / SECTOR);
    tables[tree] = { list, bytes, little: next, big: next + sectors };
    next += sectors * 2;
  }
  next += padding; // what the game reads goes further out, where the disc is faster
  for (const tree of trees) {
    for (const dir of tables[tree].list) {
      (dir.at ??= {})[tree] = next;
      (dir.sectors ??= {})[tree] = placeRecords(dir, tree);
      next += dir.sectors[tree];
    }
  }
  const placed = new Map(dirs.flatMap((d) => d.files).map((f) => [f.path, f])), places = [];
  for (const { path } of files) {
    const f = placed.get(path);
    f.at = next;
    if (f.blob.size) parts.push({ at: next, blob: f.blob });
    places.push({ path, at: next, size: f.blob.size });
    next += Math.ceil(f.blob.size / SECTOR);
  }
  next += 150; // for programs that read ahead

  const make = (sectors) => { const a = new Uint8Array(sectors * SECTOR); return [a, viewOf(a)]; };
  for (const tree of trees) {
    const { list, bytes, little, big } = tables[tree];
    const record = (a, dv, at, size, id, e) => {
      a[at] = size;
      both(dv, at + 2, start + (e.dirs ? e.at[tree] : e.at));
      both(dv, at + 10, e.dirs ? e.sectors[tree] * SECTOR : e.blob.size);
      a.set(stamp, at + 18);
      a[at + 25] = e.dirs ? 2 : 0;
      both16(dv, at + 28, 1);
      a[at + 32] = id.length;
      a.set(id, at + 33);
    };
    for (const dir of list) {
      const [a, dv] = make(dir.sectors[tree]);
      placeRecords(dir, tree, (at, size, id, e) => record(a, dv, at, size, id, e));
      parts.push({ at: dir.at[tree], blob: new Blob([a]) });
    }
    for (const [at, isLittle] of [[little, true], [big, false]]) {
      const [a, dv] = make(big - little);
      let p = 0;
      for (const dir of list) {
        const id = dir === root ? new Uint8Array(1) : dir[tree];
        a[p] = id.length;
        dv.setUint32(p + 2, start + dir.at[tree], isLittle);
        dv.setUint16(p + 6, list.indexOf(dir.parent) + 1, isLittle);
        a.set(id, p + 8);
        p += 8 + id.length + id.length % 2;
      }
      parts.push({ at, blob: new Blob([a]) });
    }
    const [a, dv] = make(1), joliet = tree === 'joliet';
    const text = (at, size, s) => {
      const t = joliet ? ucs2(s.padEnd(Math.floor(size / 2))) : ascii(s.padEnd(size));
      a.set(t.subarray(0, size), at);
    };
    a[0] = joliet ? 2 : 1;
    a.set(ascii('CD001\x01'), 1);
    text(8, 32, joliet ? '' : 'LINUX');
    text(40, 32, 'DESCENT3');
    both(dv, 80, next);
    if (joliet) a.set(ascii('%/E'), 88);
    both16(dv, 120, 1);
    both16(dv, 124, 1);
    both16(dv, 128, SECTOR);
    both(dv, 132, bytes);
    dv.setUint32(140, start + little, true);
    dv.setUint32(148, start + big, false);
    record(a, dv, 156, 34, new Uint8Array([0]), root);
    for (const [at, size] of [[190, 128], [318, 128], [446, 128], [574, 128], [702, 37], [739, 37], [776, 37]]) text(at, size, '');
    const time = ascii(date.toISOString().replace(/[-T:.Z]/g, '').slice(0, 16));
    for (const at of [813, 830]) a.set(time, at);
    for (const at of [847, 864]) a.fill(48, at, at + 16);
    a[881] = 1;
    parts.push({ at: joliet ? 17 : 16, blob: new Blob([a]) });
  }
  const [end] = make(1);
  end.set(ascii('\xFFCD001\x01'));
  parts.push({ at: 18, blob: new Blob([end]) });
  parts.sort((a, b) => a.at - b.at);
  return { sectors: next, parts, places };
}

// The image as one blob, which takes no memory as it only refers to the files
function isoBlob({ sectors, parts }) {
  const MB = new Blob([new Uint8Array(1 << 20)]), all = [];
  const zeros = (n) => { for (; n > 0; n -= 1 << 20) all.push(n >= 1 << 20 ? MB : MB.slice(0, n)); };
  let at = 0;
  for (const p of parts) {
    zeros(p.at * SECTOR - at);
    all.push(p.blob);
    at = p.at * SECTOR + p.blob.size;
  }
  zeros(sectors * SECTOR - at);
  return new Blob(all);
}

// ---- CD-R images. See cdi_tool.cpp. The layout is after mkdcdisc, https://gitlab.com/simulant/mkdcdisc

const CDR = { SECTORS: 359845, START: 11702, PREGAP: 150, POSTGAP: 2, SILENCE: 302, STORED: 2336, PADDED: 333000 };

const edcTable = new Uint32Array(256), times2 = new Uint8Array(256), dividedBy3 = new Uint8Array(256);
for (let i = 0; i < 256; i++) {
  let edc = i;
  for (let j = 0; j < 8; j++) edc = edc >>> 1 ^ (edc & 1 ? 0xD8018001 : 0);
  edcTable[i] = edc;
  times2[i] = i << 1 ^ (i & 128 ? 0x11D : 0);
  dividedBy3[i ^ times2[i]] = i;
}

function putEdc(a, at, size) {
  let edc = 0;
  for (let i = at; i < at + size; i++) edc = edc >>> 8 ^ edcTable[(edc ^ a[i]) & 255];
  for (let i = 0; i < 4; i++) a[at + size + i] = edc >>> 8 * i;
}

// a is where the sector's 4 bytes of address would be, which count as zero
function putEcc(s, lines, length, lineStep, step, to) {
  const size = lines * length;
  for (let line = 0; line < lines; line++) {
    let index = (line >> 1) * lineStep + (line & 1), a = 0, b = 0;
    for (let i = 0; i < length; i++) {
      const v = s[index];
      index += step;
      if (index >= size) index -= size;
      a = times2[a ^ v];
      b ^= v;
    }
    a = dividedBy3[times2[a] ^ b];
    s[to + line] = a;
    s[to + line + lines] = a ^ b;
  }
}

function encodeSectors(data) { // of 2048 bytes to 2336
  const count = Math.ceil(data.length / SECTOR), out = new Uint8Array(count * CDR.STORED), s = new Uint8Array(4 + CDR.STORED);
  for (let i = 0; i < count; i++) {
    s.fill(0);
    s[6] = s[10] = 9;
    s.set(data.subarray(i * SECTOR, (i + 1) * SECTOR), 12);
    putEdc(s, 4, 8 + SECTOR);
    putEcc(s, 86, 24, 2, 86, 4 + 8 + SECTOR + 4);
    putEcc(s, 52, 43, 86, 88, 4 + 8 + SECTOR + 4 + 172);
    out.set(s.subarray(4), i * CDR.STORED);
  }
  return out;
}

function emptySectors(count) {
  const out = new Uint8Array(count * CDR.STORED);
  for (let at = 0; at < out.length; at += CDR.STORED) {
    out[at + 2] = out[at + 6] = 0x20;
    putEdc(out, at, 8 + 2324);
  }
  return out;
}

const cdiStart = () => [new Uint8Array((CDR.PREGAP + CDR.SILENCE) * 2352), emptySectors(CDR.PREGAP)];

function cdiEnd(sectors) {
  const bytes = [];
  const put = (value, size = 4) => { for (let i = 0; i < size; i++) bytes.push(value >>> 8 * i & 255); };
  const zeros = (n) => { for (; n > 0; n--) bytes.push(0); };
  const text = (s, size, fill) => { for (let i = 0; i < size; i++) bytes.push(i < s.length ? s.charCodeAt(i) : fill); };
  const session = (tracks) => { zeros(1); put(tracks, 2); zeros(4); };
  const trackHeader = () => {
    for (let i = 0; i < 2; i++) put(0x00010000), zeros(2), put(0xFFFFFFFF);
    put(0x1000AB, 3);
    put(2, 1);
    put(32, 1);
    text('descent3.cdi', 32, 0);
    zeros(11);
    for (const v of [2, 0, 0x80000000, 360000, 0x980000]) put(v);
  };
  const track = (number, lba, length, audio) => {
    const mode = audio ? 0 : 2, total = CDR.PREGAP + length;
    trackHeader();
    put(2, 2);
    put(CDR.PREGAP);
    put(length);
    zeros(6);
    for (const v of [mode, 0, number, 0, lba, total]) put(v);
    zeros(16);
    put(audio ? 2 : 1);
    put(audio ? 0 : 4);
    zeros(1);
    put(total);
    zeros(21);
    for (const v of [0xFFFFFFFF, 0xFFFFFFFF, 1, 0x80, 2, 0x10, 44100]) put(v);
    zeros(42);
    put(0xFFFFFFFF);
    zeros(12);
    put(mode, 1);
    zeros(7);
    put(lba);
  };
  put(2, 1);
  session(1);
  track(0, 0, CDR.SILENCE, true);
  session(1);
  track(1, CDR.START, sectors + CDR.POSTGAP, false);
  session(0);
  trackHeader();
  put(CDR.START + 4500 + CDR.PREGAP + sectors + CDR.POSTGAP + 2250);
  put(32, 1);
  text('DESCENT3', 32, 32);
  zeros(1);
  put(1);
  put(1);
  zeros(29);
  put(0x80000006);
  put(bytes.length + 4);
  return [emptySectors(CDR.POSTGAP), Uint8Array.from(bytes)];
}

// ---- Smaller movies. This gives the same bytes as movie_tool.cpp, which explains it.

const MVE = { END_OF_CHUNK: 1, INIT_VIDEO: 5, OTHER_SOUND: 9, MAP: 15, VIDEO: 17, UNKNOWN_20: 20, UNKNOWN_21: 21, FILE_HEADER: 26, VIDEO_HEADER: 14 };
const RED = 3, GREEN = 5, BLUE = 2, AVERAGE_WEIGHT = 3, FAR = 1 << 30;
const COARSE = 400, FINE = 2, SAMPLED = [40, 110], LARGEST_PICTURE = 40000;

// data: the map, and right after it what mveParts() gives for the picture, without the header
function mveDecode(frame, previous, width, height, map, source) {
  const data = new Uint8Array(source.length + 128), limit = source.length, across = width / 8;
  data.set(source);
  let d = 2, offsets = Math.min(data[0] | data[1] << 8, limit), dest = 0;
  const last = (height - 8) * width + width - 8, c = [0, 0, 0, 0];
  const color = () => (d += 2, data[d - 2] | data[d - 1] << 8);
  const copyFrom = (from, x, y) => {
    let at = dest + x + y * width, to = dest;
    if (at < 0 || at > last) return;
    for (let row = 0; row < 8; row++, at += width, to += width) for (let i = 0; i < 8; i++) frame[to + i] = from[at + i];
  };
  const fill = (x0, y0, w, h, cw, ch, bits) => {
    let value = 0, have = 0;
    const mask = (1 << bits) - 1;
    for (let y = 0; y < h; y += ch) {
      for (let x = 0; x < w; x += cw) {
        if (!have) value = data[d++], have = 8;
        const v = c[value & mask] & 0x7FFF;
        for (let j = 0; j < ch; j++) for (let i = 0; i < cw; i++) frame[dest + (y0 + y + j) * width + x0 + x + i] = v;
        value >>= bits;
        have -= bits;
      }
    }
  };
  for (let block = 0; block < across * (height / 8); block++) {
    dest = Math.floor(block / across) * 8 * width + block % across * 8;
    const op = block & 1 ? map[block >> 1] >> 4 : map[block >> 1] & 15;
    if (d > limit || offsets > limit) return;
    if (op === 0) copyFrom(previous, 0, 0);
    else if (op === 2 || op === 3) {
      const i = data[offsets++], sign = op === 2 ? 1 : -1;
      if (i < 56) copyFrom(frame, sign * (8 + i % 7), sign * Math.floor(i / 7));
      else copyFrom(frame, sign * (-14 + (i - 56) % 29), sign * (8 + Math.floor((i - 56) / 29)));
    } else if (op === 4) {
      const i = data[offsets++];
      copyFrom(previous, (i & 15) - 8, (i >> 4) - 8);
    } else if (op === 5) {
      d += 2;
      copyFrom(previous, data[d - 2] << 24 >> 24, data[d - 1] << 24 >> 24);
    } else if (op === 7 || op === 9) {
      const count = op === 7 ? 2 : 4;
      for (let i = 0; i < count; i++) c[i] = color();
      const first = c[0] >= 0x8000, third = count === 4 && c[2] >= 0x8000;
      if (op === 7) fill(0, 0, 8, 8, first ? 2 : 1, first ? 2 : 1, 1);
      else fill(0, 0, 8, 8, first !== third ? 2 : 1, third ? 2 : 1, 2);
    } else if (op === 8 || op === 10) {
      const bits = op === 8 ? 1 : 2, halves = data[d + 1] >= 128, rows = halves && data[d + 8 * bits + 1] >= 128;
      for (let i = 0; i < 4; i++) {
        if (!halves || !(i & 1)) for (let k = 0; k < 2 * bits; k++) c[k] = color();
        if (!rows) fill((i & 2) * 2, (i & 1) * 4, 4, 4, 1, 1, bits);
        else if (!(i & 1)) fill(0, i * 2, 8, 4, 1, 1, bits);
      }
    } else if (op >= 11 && op <= 14) {
      const cell = 1 << (op - 11);
      for (let y = 0; y < 8; y += cell) {
        for (let x = 0; x < 8; x += cell) {
          const v = color() & 0x7FFF;
          for (let j = 0; j < cell; j++) for (let i = 0; i < cell; i++) frame[dest + (y + j) * width + x + i] = v;
        }
      }
    } else if (op === 15) {
      const a = color() & 0x7FFF, b = color() & 0x7FFF;
      for (let i = 0; i < 64; i++) frame[dest + (i >> 3) * width + (i & 7)] = (i + (i >> 3)) & 1 ? b : a;
    }
  }
}

// Calls each(op, version, data) for the parts of a chunk
function mveParts(chunk, each) {
  for (let p = 0; p + 4 <= chunk.length;) {
    const n = chunk[p] | chunk[p + 1] << 8;
    if (p + 4 + n > chunk.length) return;
    each(chunk[p + 2], chunk[p + 3], chunk.subarray(p + 4, p + 4 + n));
    p += 4 + n;
  }
}

const mveSoundOnly = (op) => op !== MVE.OTHER_SOUND && op !== MVE.UNKNOWN_20 && op !== MVE.UNKNOWN_21;

// Finds the cuts. Returns null if this isn't a movie this knows, which then stays as it is.
async function mveScan(blob) {
  const PIECE = 4 << 20;
  let piece = await readBytes(blob, 0, Math.min(PIECE, blob.size)), base = 0;
  if (piece.length < MVE.FILE_HEADER || latin1.decode(piece.subarray(0, 18)) !== 'Interplay MVE File') return null;
  const m = { width: 0, height: 0, segments: [] };
  let buffers = null, map = null, good = true, at = MVE.FILE_HEADER;
  while (at + 4 <= blob.size && good) {
    if (at + 65540 > base + piece.length && base + piece.length < blob.size) {
      base = at;
      piece = await readBytes(blob, base, Math.min(base + PIECE, blob.size));
    }
    const p = at - base, size = piece[p] | piece[p + 1] << 8, next = at + 4 + size;
    if (next > blob.size) return null;
    let pictures = 0, fixed = 4;
    mveParts(piece.subarray(p + 4, p + 4 + size), (op, version, d) => {
      if (op === MVE.VIDEO) fixed += 4;
      else if (mveSoundOnly(op)) fixed += 4 + d.length;
      if (op === MVE.INIT_VIDEO) {
        good &&= version >= 2 && d.length >= 8 && (d[6] | d[7] << 8) === 1;
        if (!good) return;
        const w = (d[0] | d[1] << 8) * 8, h = (d[2] | d[3] << 8) * 8;
        if (m.width) return void (good = m.width === w && m.height === h);
        m.width = w, m.height = h;
        good = w >= 16 && h >= 16 && w <= 1024 && h <= 1024 && w % 16 === 0;
        if (good) buffers = [new Uint16Array(w * h), new Uint16Array(w * h)];
      } else if (op === MVE.MAP) {
        good &&= d.length === m.width * m.height / 128;
        map = d;
      } else if (op === MVE.VIDEO) {
        good &&= m.width && map && d.length >= MVE.VIDEO_HEADER + 2 && ++pictures === 1;
        if (!good) return;
        const first = !m.segments.length;
        const before = first || m.segments.at(-1).frames >= 24 ? [buffers[0].slice(), buffers[1].slice()] : null;
        if (d[12] & 1) buffers.reverse();
        mveDecode(buffers[0], buffers[1], m.width, m.height, map, d.subarray(MVE.VIDEO_HEADER));
        let changed = 0, count = 0;
        if (before && !first) {
          for (let i = 5; i < m.width * m.height; i += 37, count++) {
            const a = buffers[0][i], b = buffers[1][i];
            if (Math.abs((a >> 10) - (b >> 10)) + Math.abs((a >> 5 & 31) - (b >> 5 & 31)) + Math.abs((a & 31) - (b & 31)) > 6) changed++;
          }
        }
        if (first || (count && changed * 2 > count)) {
          if (!first) m.segments.at(-1).end = at;
          m.segments.push({ begin: first ? MVE.FILE_HEADER : at, end: 0, frames: 0, fixed: 0, buffers: before });
          if (first) m.segments[0].fixed = m.lead ?? 0;
        }
        m.segments.at(-1).frames++;
      }
    });
    if (m.segments.length) m.segments.at(-1).fixed += fixed;
    else m.lead = (m.lead ?? 0) + fixed;
    at = next;
  }
  if (!good || !m.segments.length) return null;
  m.segments.at(-1).end = at;
  return m;
}

class MveEncoder {
  constructor(W, H) {
    const planes = () => [new Int16Array(W * H), new Int16Array(W * H), new Int16Array(W * H)];
    this.W = W, this.H = H;
    this.source = planes(), this.result = [planes(), planes()], this.current = 0;
    this.motion = new Int16Array(W / 8 * (H / 8) * 2);
    this.px = new Int32Array(192), this.part = new Int32Array(96);
    this.s0 = this.s1 = this.s2 = 0; // of the result minus the block
    this.colors = new Int32Array(12), this.which = new Uint8Array(64);
    this.bestColors = new Int32Array(12), this.bestWhich = new Uint8Array(64);
    this.t = new Float64Array(64), this.groups = new Int32Array(16);
    this.data = new Uint8Array(128);
    const n = W / 8 * (H / 8);
    this.cost = 0, this.op = new Uint8Array(n), this.offset = new Int16Array(n), this.size = new Uint8Array(n), this.bytes = new Uint8Array(n * 128);
    this.i = 0;
  }

  split(frame, [r, g, b]) {
    for (let i = 0; i < frame.length; i++) {
      const v = frame[i];
      r[i] = v >> 10 & 31;
      g[i] = v >> 5 & 31;
      b[i] = v & 31;
    }
  }

  assume(last, before) {
    this.split(last, this.result[this.current]);
    this.split(before, this.result[this.current ^ 1]);
  }

  // Returns the map and the picture
  frame(frame, known, price, header, version) {
    const { W, H } = this, blocks = W / 8 * (H / 8);
    this.split(frame, this.source);
    this.current ^= 1;
    const before = this.motion.slice();
    let size, extra;
    for (;; price *= 1.5) {
      size = MVE.VIDEO_HEADER + 2, extra = 0;
      this.motion.set(before);
      for (let i = 0; i < blocks; i++) {
        this.block(i, known, price);
        size += this.size[i];
        if (this.offset[i] >= 0) extra++;
      }
      if (size + extra <= LARGEST_PICTURE) break;
    }
    const out = new Uint8Array(4 + blocks / 2 + 4 + size + extra);
    out.set([blocks / 2 & 255, blocks / 2 >> 8, MVE.MAP, 0]);
    for (let i = 0; i < blocks; i += 2) out[4 + i / 2] = this.op[i] | this.op[i + 1] << 4;
    let at = 4 + blocks / 2;
    out.set([size + extra & 255, size + extra >> 8, MVE.VIDEO, version], at);
    out.set(header.subarray(0, MVE.VIDEO_HEADER), at + 4);
    out[at + 4 + 12] |= 1;
    const start = at + 4 + MVE.VIDEO_HEADER, length = size - MVE.VIDEO_HEADER;
    out[start] = length & 255;
    out[start + 1] = length >> 8;
    at = start + 2;
    let offsets = start + length;
    for (let i = 0; i < blocks; i++) {
      if (this.offset[i] >= 0) out[offsets++] = this.offset[i];
      for (let k = 0; k < this.size[i]; k++) out[at++] = this.bytes[i * 128 + k];
    }
    const pixels = [0, 1].map((k) => {
      const [r, g, b] = this.result[this.current ^ k], p = new Uint16Array(W * H);
      for (let i = 0; i < p.length; i++) p[i] = r[i] << 10 | g[i] << 5 | b[i];
      return p;
    });
    mveDecode(pixels[0], pixels[1], W, H, out.subarray(4, 4 + blocks / 2), out.subarray(start));
    this.split(pixels[0], this.result[this.current]);
    return out;
  }

  distance(at, [r1, g1, b1], from, best) {
    const [r, g, b] = this.source, W = this.W;
    let total = 0;
    for (let y = 0; y < 8; y++, at += W, from += W) {
      let x = 0, z = 0, w = 0;
      for (let i = 0; i < 8; i++) {
        const dr = r[at + i] - r1[from + i], dg = g[at + i] - g1[from + i], db = b[at + i] - b1[from + i];
        x += dr * dr;
        z += dg * dg;
        w += db * db;
      }
      total += x * RED + z * GREEN + w * BLUE;
      if (total >= best) return total;
    }
    return total;
  }

  // Finds the best colors for n pixels of p
  bestOf(p, n, count) {
    const { colors, which, t, groups: s } = this;
    let r = 0, g = 0, b = 0;
    for (let i = 0; i < n * 3; i += 3) r += p[i], g += p[i + 1], b += p[i + 2];
    if (count === 1) {
      const cr = colors[0] = (r + (n >> 1)) / n | 0, cg = colors[1] = (g + (n >> 1)) / n | 0, cb = colors[2] = (b + (n >> 1)) / n | 0;
      let error = 0;
      for (let i = 0; i < n * 3; i += 3) {
        const x = p[i] - cr, y = p[i + 1] - cg, z = p[i + 2] - cb;
        error += RED * x * x + GREEN * y * y + BLUE * z * z;
      }
      this.s0 += cr * n - r, this.s1 += cg * n - g, this.s2 += cb * n - b;
      return error;
    }
    let c0 = 0, c1 = 0, c2 = 0, c3 = 0, c4 = 0, c5 = 0;
    for (let i = 0; i < n * 3; i += 3) {
      const x = p[i] * n - r, y = p[i + 1] * n - g, z = p[i + 2] * n - b;
      c0 += x * x, c1 += x * y, c2 += x * z, c3 += y * y, c4 += y * z, c5 += z * z;
    }
    let x = 0.6, y = 0.7, z = 0.4;
    for (let i = 0; i < 4; i++) {
      const a = c0 * x + c1 * y + c2 * z, e = c1 * x + c3 * y + c4 * z, d = c2 * x + c4 * y + c5 * z;
      const length = Math.sqrt(a * a + e * e + d * d);
      if (length < 1e-6) break;
      x = a / length, y = e / length, z = d / length;
    }
    let low = 1e9, high = -1e9;
    for (let i = 0; i < n; i++) {
      const v = t[i] = p[i * 3] * x + p[i * 3 + 1] * y + p[i * 3 + 2] * z;
      if (v < low) low = v;
      if (v > high) high = v;
    }
    for (let i = 0; i < n; i++) which[i] = high - low < 1e-3 ? 0 : Math.min(count - 1, (t[i] - low) / (high - low) * count | 0);

    let best = FAR, b0 = 0, b1 = 0, b2 = 0;
    for (let pass = 0; pass < 4; pass++) {
      s.fill(0);
      for (let i = 0; i < n; i++) {
        const to = which[i] * 4;
        s[to] += p[i * 3], s[to + 1] += p[i * 3 + 1], s[to + 2] += p[i * 3 + 2], s[to + 3]++;
      }
      for (let k = 0; k < count; k++) {
        const m = s[k * 4 + 3], from = (k * n / count | 0) * 3;
        for (let j = 0; j < 3; j++) colors[k * 3 + j] = m ? (s[k * 4 + j] + (m >> 1)) / m | 0 : p[from + j];
      }
      let error = 0, g0 = 0, g1 = 0, g2 = 0;
      for (let i = 0; i < n; i++) {
        const pr = p[i * 3], pg = p[i * 3 + 1], pb = p[i * 3 + 2];
        let nearest = FAR, w = 0;
        for (let k = 0; k < count * 3; k += 3) {
          const dr = pr - colors[k], dg = pg - colors[k + 1], db = pb - colors[k + 2], d = RED * dr * dr + GREEN * dg * dg + BLUE * db * db;
          if (d < nearest) nearest = d, w = k;
        }
        which[i] = w / 3;
        error += nearest;
        g0 += colors[w], g1 += colors[w + 1], g2 += colors[w + 2];
      }
      if (error >= best) break;
      best = error, b0 = g0, b1 = g1, b2 = g2;
      this.bestColors.set(colors);
      this.bestWhich.set(which);
    }
    colors.set(this.bestColors);
    which.set(this.bestWhich);
    this.s0 += b0 - r, this.s1 += b1 - g, this.s2 += b2 - b;
    return best;
  }

  putColors(to, count, first = false, third = false) {
    const { colors, data } = this;
    for (let k = 0; k < count; k++) {
      const v = colors[k * 3] << 10 | colors[k * 3 + 1] << 5 | colors[k * 3 + 2] | ((k === 0 && first) || (k === 2 && third) ? 0x8000 : 0);
      data[to++] = v & 255;
      data[to++] = v >> 8;
    }
    return to;
  }

  putWhich(to, n, bits) {
    for (let i = 0; i < n; i += 8 / bits) {
      let v = 0;
      for (let k = 0; k < 8 / bits; k++) v |= this.which[i + k] << k * bits;
      this.data[to++] = v;
    }
    return to;
  }

  cells(w, h, count, to) {
    const { px, colors, data } = this, bits = count / 2;
    this.s0 = this.s1 = this.s2 = 0;
    let total = 0, value = 0, have = 0;
    for (let y = 0; y < 8; y += h) {
      for (let x = 0; x < 8; x += w) {
        let nearest = FAR, best = 0;
        for (let k = 0; k < count * 3; k += 3) {
          let d = 0;
          for (let j = 0; j < h; j++) {
            for (let i = 0; i < w; i++) {
              const at = ((y + j) * 8 + x + i) * 3, dr = px[at] - colors[k], dg = px[at + 1] - colors[k + 1], db = px[at + 2] - colors[k + 2];
              d += RED * dr * dr + GREEN * dg * dg + BLUE * db * db;
            }
          }
          if (d < nearest) nearest = d, best = k;
        }
        total += nearest;
        this.s0 += colors[best] * w * h, this.s1 += colors[best + 1] * w * h, this.s2 += colors[best + 2] * w * h;
        value |= best / 3 << have;
        have += bits;
        if (have === 8) data[to++] = value, value = have = 0;
      }
    }
    this.s0 -= this.t0, this.s1 -= this.t1, this.s2 -= this.t2;
    return total;
  }

  offer(price, op, error, size, offset = -1) {
    const average = AVERAGE_WEIGHT * (RED * this.s0 * this.s0 + GREEN * this.s1 * this.s1 + BLUE * this.s2 * this.s2) >> 6;
    const cost = error + average + price * (size + (offset >= 0 ? 1 : 0)), i = this.i;
    if (cost >= this.cost) return;
    this.cost = cost, this.op[i] = op, this.offset[i] = offset, this.size[i] = size;
    for (let k = 0, to = i * 128; k < size; k++) this.bytes[to + k] = this.data[k];
  }

  offerCopy(price, op, at, picture, from, size, offset = -1) {
    const error = this.distance(at, picture, from, FAR), [r, g, b] = picture;
    let s0 = 0, s1 = 0, s2 = 0;
    for (let y = 0; y < 8; y++, from += this.W) for (let x = 0; x < 8; x++) s0 += r[from + x], s1 += g[from + x], s2 += b[from + x];
    this.s0 = s0 - this.t0, this.s1 = s1 - this.t1, this.s2 = s2 - this.t2;
    this.offer(price, op, error, size, offset);
  }

  // Leaves the best movement in mx and my
  search(index, at, bx, by, price) {
    const last = this.result[this.current ^ 1], { W, H, motion } = this, across = W / 8;
    let best = FAR, x = 0, y = 0;
    const attempt = (tx, ty) => {
      if (tx > 127 || tx < -127 || ty > 127 || ty < -127 || bx + tx < 0 || by + ty < 0 || bx + tx + 8 > W || by + ty + 8 > H) return;
      const d = this.distance(at, last, at + tx + ty * W, best);
      if (d < best) best = d, x = tx, y = ty;
    };
    const refine = (step) => {
      for (; step; step >>= 1) {
        for (let i = 0; i < 4; i++) {
          const cx = x, cy = y;
          for (let k = 0; k < 9; k++) attempt(cx + (k % 3 - 1) * step, cy + ((k / 3 | 0) - 1) * step);
          if (cx === x && cy === y) break;
        }
      }
    };
    attempt(motion[index * 2], motion[index * 2 + 1]);
    if (bx) attempt(motion[index * 2 - 2], motion[index * 2 - 1]);
    if (by) {
      const above = (index - across) * 2;
      attempt(motion[above], motion[above + 1]);
      if (bx + 8 < W) attempt(motion[above + 2], motion[above + 3]);
    }
    refine(1);
    if (best > price * 6) {
      for (let ty = -8; ty <= 8; ty += 4) for (let tx = -8; tx <= 8; tx += 4) attempt(tx, ty);
      refine(2);
    }
    if (best > price * 16) {
      for (let ty = -24; ty <= 24; ty += 8) for (let tx = -40; tx <= 40; tx += 8) attempt(tx, ty);
      refine(4);
    }
    this.mx = x, this.my = y;
  }

  take(x0, y0, w, h) {
    for (let y = 0, to = 0; y < h; y++) for (let x = 0, from = ((y0 + y) * 8 + x0) * 3; x < w * 3; x++) this.part[to++] = this.px[from++];
  }

  // Two or four colors, in halves or quarters
  parts(price, op, count, layout) {
    let sum = 0, p = 0;
    this.s0 = this.s1 = this.s2 = 0;
    for (let i = 0; i < (layout === 2 ? 4 : 2); i++) {
      if (layout === 0) this.take(0, i * 4, 8, 4);
      else if (layout === 1) this.take(i * 4, 0, 4, 8);
      else this.take((i & 2) * 2, (i & 1) * 4, 4, 4);
      const n = layout === 2 ? 16 : 32;
      sum += this.bestOf(this.part, n, count);
      p = this.putColors(p, count, layout === 0 || (layout === 1 && i === 0));
      p = this.putWhich(p, n, count / 2);
    }
    this.offer(price, op, sum, p);
  }

  block(index, known, price) {
    const { W, source, px, motion, data, colors } = this, across = W / 8, bx = index % across * 8, by = (index / across | 0) * 8, at = by * W + bx;
    const [r, g, b] = source;
    let t0 = 0, t1 = 0, t2 = 0, q0 = 0, q1 = 0, q2 = 0;
    for (let y = 0, to = 0; y < 8; y++) {
      for (let x = 0, from = at + y * W; x < 8; x++, from++) {
        const vr = px[to++] = r[from], vg = px[to++] = g[from], vb = px[to++] = b[from];
        t0 += vr, t1 += vg, t2 += vb, q0 += vr * vr, q1 += vg * vg, q2 += vb * vb;
      }
    }
    this.t0 = t0, this.t1 = t1, this.t2 = t2;
    const detail = RED * (q0 * 64 - t0 * t0) + GREEN * (q1 * 64 - t1 * t1) + BLUE * (q2 * 64 - t2 * t2) >> 6;
    price *= 0.3 + 1.1 * Math.min(1, Math.sqrt(detail / 25600));
    this.i = index, this.cost = 1e30;
    const last = this.result[this.current ^ 1];

    motion[index * 2] = motion[index * 2 + 1] = 0;
    if (known >= 1) this.offerCopy(price, 0, at, last, at, 0);
    if (known >= 2) this.offerCopy(price, 1, at, this.result[this.current], at, 0);
    if (this.cost <= price) return;
    if (known >= 1) {
      this.search(index, at, bx, by, price);
      const x = this.mx, y = this.my;
      if (x || y) {
        motion[index * 2] = x, motion[index * 2 + 1] = y;
        const from = at + x + y * W;
        if (x >= -8 && x < 8 && y >= -8 && y < 8) {
          this.offerCopy(price, 4, at, last, from, 0, y + 8 << 4 | x + 8);
        } else {
          data[0] = x, data[1] = y;
          this.offerCopy(price, 5, at, last, from, 2);
        }
      }
    }
    if (this.cost <= price * 2) return;

    const start = () => { this.s0 = this.s1 = this.s2 = 0; };
    start();
    let error = this.bestOf(px, 64, 1);
    this.putColors(0, 1);
    this.offer(price, 14, error, 2);

    let twice = t0 + 16 >> 5;
    const r1 = twice >> 1, r2 = Math.min(31, twice - r1);
    twice = t1 + 16 >> 5;
    const g1 = twice >> 1, g2 = Math.min(31, twice - g1);
    twice = t2 + 16 >> 5;
    const b1 = twice >> 1, b2 = Math.min(31, twice - b1);
    this.s0 = (r1 + r2) * 32 - t0, this.s1 = (g1 + g2) * 32 - t1, this.s2 = (b1 + b2) * 32 - t2;
    error = 0;
    for (let i = 0; i < 64; i++) {
      const second = (i + (i >> 3)) & 1;
      const x = px[i * 3] - (second ? r2 : r1), y = px[i * 3 + 1] - (second ? g2 : g1), z = px[i * 3 + 2] - (second ? b2 : b1);
      error += RED * x * x + GREEN * y * y + BLUE * z * z;
    }
    const one = r1 << 10 | g1 << 5 | b1, two = r2 << 10 | g2 << 5 | b2;
    data[0] = one, data[1] = one >> 8, data[2] = two, data[3] = two >> 8;
    this.offer(price, 15, error, 4);

    start();
    error = 0;
    let to = 0;
    for (let i = 0; i < 4; i++) {
      this.take((i & 1) * 4, (i & 2) * 2, 4, 4);
      error += this.bestOf(this.part, 16, 1);
      to = this.putColors(to, 1);
    }
    this.offer(price, 13, error, 8);

    start();
    error = this.bestOf(px, 64, 2);
    this.putWhich(this.putColors(0, 2), 64, 1);
    this.offer(price, 7, error, 12);
    error = this.cells(2, 2, 2, this.putColors(0, 2, true));
    this.offer(price, 7, error, 6);
    if (this.cost <= price * 10) return;

    for (let layout = 0; layout < 3; layout++) this.parts(price, 8, 2, layout);
    start();
    error = this.bestOf(px, 64, 4);
    this.putWhich(this.putColors(0, 4), 64, 2);
    this.offer(price, 9, error, 24);
    error = this.cells(2, 2, 4, this.putColors(0, 4, false, true));
    this.offer(price, 9, error, 12);
    error = this.cells(2, 1, 4, this.putColors(0, 4, true, false));
    this.offer(price, 9, error, 16);
    error = this.cells(1, 2, 4, this.putColors(0, 4, true, true));
    this.offer(price, 9, error, 16);
    if (this.cost <= price * 26) return;
    for (let layout = 0; layout < 3; layout++) this.parts(price, 10, 4, layout);
    start();
    for (let i = 0; i < 64; i++) {
      const v = px[i * 3] << 10 | px[i * 3 + 1] << 5 | px[i * 3 + 2];
      data[i * 2] = v, data[i * 2 + 1] = v >> 8;
    }
    this.offer(price, 11, 0, 128);
  }
}

// Compresses a segment, or if sample is set, only some frames of it. Returns the size of the pictures then, for all frames.
async function mveCompress({ blob, width, height, segment, price, sample }) {
  const encoder = new MveEncoder(width, height), f = await readBytes(blob, segment.begin, segment.end), out = [];
  const buffers = segment.buffers.map((b) => b.slice());
  let map = null, frame = 0, first = 0, others = 0, count = 0;
  for (let at = 0; at < f.length;) {
    const size = f[at] | f[at + 1] << 8, head = f.slice(at, at + 4);
    let length = 0;
    const put = (a) => { out.push(a); length += a.length; };
    out.push(head);
    mveParts(f.subarray(at + 4, at + 4 + size), (op, version, d) => {
      if (op === MVE.MAP) {
        map = d;
      } else if (op === MVE.VIDEO) {
        if (d[12] & 1) buffers.reverse();
        const phase = frame % 48, before = sample && frame && phase === 24 ? buffers[0].slice() : null;
        mveDecode(buffers[0], buffers[1], width, height, map, d.subarray(MVE.VIDEO_HEADER));
        if (!sample) {
          put(encoder.frame(buffers[0], Math.min(frame, 2), price, d, version));
        } else if (frame === 0 || (phase >= 24 && phase < 35)) {
          if (phase === 24) encoder.assume(buffers[1], before);
          const video = encoder.frame(buffers[0], frame ? 2 : 0, price, d, version).length - 8 - width * height / 128;
          if (frame === 0) first = video;
          else if (phase > 26) others += video, count++;
        }
        frame++;
      } else if (!sample && mveSoundOnly(op)) {
        put(new Uint8Array([d.length & 255, d.length >> 8, op, version]));
        put(d);
      }
    });
    head[0] = length & 255;
    head[1] = length >> 8;
    at += 4 + size;
  }
  return sample ? first + (count ? others / count : first / 8) * (frame - 1) : new Blob(out);
}

// Makes movies fit in that many bytes together. movies: Map from path to Blob, run(op, arg): has something done elsewhere,
// step(part): is told about the progress. Returns a Map like movies.
async function shrinkMovies(movies, budget, run, step) {
  const all = await Promise.all([...movies].map(async ([path, blob]) => ({ path, blob, ...await run('scan', blob) })));
  const jobs = [], tell = (from, to) => { let done = 0, sum = 0; return (n, whole) => { sum = whole; done += n; step(from + (to - from) * done / sum); }; };
  let fixed = 0;
  for (const m of all) {
    budget -= SECTOR;
    fixed += m.segments ? MVE.FILE_HEADER : m.blob.size;
    for (const segment of m.segments ?? []) {
      fixed += segment.fixed;
      jobs.push({ m, segment, sampled: [0, 0], price: 0, out: null });
    }
  }
  const compress = (j, price, sample = false) => run('movie', { blob: j.m.blob, width: j.m.width, height: j.m.height, segment: j.segment, price, sample });
  const order = [...jobs].sort((a, b) => b.segment.frames - a.segment.frames), frames = jobs.reduce((n, j) => n + j.segment.frames, 0);
  let told = tell(0.02, 0.3);
  step(0.02);
  await Promise.all(order.flatMap((j) => SAMPLED.map(async (price, k) => {
    j.sampled[k] = await compress(j, price, true);
    told(j.segment.frames, frames * 2);
  })));
  const sizes = [0, 1].map((k) => jobs.reduce((n, j) => n + j.sampled[k], 0));
  const power = Math.log(sizes[0] / sizes[1]) / Math.log(SAMPLED[1] / SAMPLED[0]), room = Math.max(1, (budget - fixed) * 0.99);
  let price = Math.min(COARSE, Math.max(FINE, SAMPLED[0] * Math.pow(sizes[0] / room, 1 / power)));
  price = Math.round(price * 8) / 8;
  told = tell(0.3, 0.75);
  await Promise.all(order.map(async (j) => {
    j.price = price;
    j.out = await compress(j, price);
    told(j.segment.frames, frames);
  }));
  let total = all.reduce((n, m) => n + (m.segments ? MVE.FILE_HEADER : m.blob.size), 0) + jobs.reduce((n, j) => n + j.out.size, 0);
  for (let round = 0; round < 12; round++) {
    const over = total > budget;
    let want = over ? (total - budget) * 1.15 : (budget - total) * 0.9;
    if (!over && want < budget * 0.004) break;
    const factor = over ? 1.3 : 1 / 1.3, change = Math.abs(1 - Math.pow(factor, -power)), again = [], lowest = Math.min(...jobs.map((j) => j.price));
    for (let pass = 0; pass < 2 && !again.length; pass++) {
      for (const j of order) {
        const gain = Math.max(0, j.out.size - j.segment.fixed) * change;
        if (j.price > lowest * 1.01 || (gain > want && !(over && pass && !again.length))) continue;
        want -= gain;
        again.push(j);
      }
    }
    if (!again.length) break;
    told = tell(0.75, round ? 0.75 : 0.98);
    const count = again.reduce((n, j) => n + j.segment.frames, 0);
    const outs = await Promise.all(again.map(async (j) => {
      const out = await compress(j, j.price * factor);
      told(j.segment.frames, count);
      return out;
    }));
    again.forEach((j, i) => {
      const now = total - j.out.size + outs[i].size;
      if (!over && now > budget) return;
      total = now, j.price *= factor, j.out = outs[i];
    });
    if (!over) break;
  }
  if (total > budget) return null;
  step(1);
  return new Map(all.map((m) => [m.path, m.segments ? new Blob([m.blob.slice(0, MVE.FILE_HEADER), ...jobs.filter((j) => j.m === m).map((j) => j.out)]) : m.blob]));
}

// ---- The images on offer

const PROGRAM_FILES = ['CREDITS.TXT', 'd3-dreamcast.hog', 'd3-dreamcast.hog.idx'];
// Multiplayer missions. The levels of the small ones are in d3.hog.
const SMALL_NET_LEVELS = ['bedlam', 'dementia', 'frenzy', 'fury'].map((n) => `missions/${n}.mn3`);
const NET_LEVELS = ['mayhem', 'chaos', 'bsidectf', 'bside', 'havoc'].map((n) => `missions/${n}.mn3`);
const BASE = ['d3.hog', 'extra1.hog', 'extra13.hog', 'missions/d3voice1.hog', 'missions/d3voice2.hog', 'missions/training.mn3', ...SMALL_NET_LEVELS];
const MAIN = ['missions/d3.mn3', 'missions/d3_2.mn3'];
const MERC = ['extra.hog', 'missions/merc.mn3'];
const LEVELS = ['bluedev', 'kata12', 'poe', 'stonecutter', 'tri-pod'].map((n) => `missions/${n}.mn3`);
// If there isn't room for all movies, the first ones go on the disc
const MAIN_MOVIES = ['intro.mve', 'level5.mve', 'dolby1.mv8', 'level1.mve', 'end.mve'].map((n) => 'movies/' + n);
const MERC_MOVIES = ['mi.mve', 'me.mve', 'dolby1.mv8'].map((n) => 'movies/' + n);
const ALL_FILES = [...new Set([...BASE, ...MAIN, ...MERC, ...LEVELS, ...NET_LEVELS, ...MAIN_MOVIES, ...MERC_MOVIES])];
const GDROM_SECTORS = 504150;

const IMAGES = {
  gdi: { format: 'gdi', needs: ['d3.hog', ...MAIN], files: [...BASE, ...MAIN, ...MERC, ...LEVELS, ...NET_LEVELS], movies: [...MAIN_MOVIES, ...MERC_MOVIES], limit: Infinity },
  gdiMain: { format: 'gdi', needs: ['d3.hog', ...MAIN], files: [...BASE, ...MAIN], movies: [...MAIN_MOVIES, ...NET_LEVELS], limit: GDROM_SECTORS },
  gdiMerc: { format: 'gdi', needs: ['d3.hog', ...MERC], files: [...BASE, ...MERC, ...LEVELS, ...NET_LEVELS], movies: MERC_MOVIES, limit: GDROM_SECTORS },
  cdiMain: { format: 'cdi', needs: ['d3.hog', ...MAIN], files: [...BASE, ...MAIN], movies: MAIN_MOVIES, shrink: true },
  cdiMerc: { format: 'cdi', needs: ['d3.hog', ...MERC], files: [...BASE, ...MERC, ...LEVELS, ...NET_LEVELS], movies: MERC_MOVIES, shrink: true },
};
const DEMO_FILES = ['d3.hog', 'extra.hog', 'extra13.hog', 'ppics.hog', 'missions/demo.mn3'];
for (const format of ['gdi', 'cdi'])
  IMAGES[format + 'Demo'] = { format, demo: true, needs: ['d3.hog', 'missions/demo.mn3'], files: DEMO_FILES, movies: [], limit: format === 'gdi' ? GDROM_SECTORS : undefined };
for (const i of Object.values(IMAGES)) i.limit ??= CDR.SECTORS - CDR.START - CDR.POSTGAP;

const hasIndex = (path) => /^[^/]+\.hog$/.test(path);
const hasTextures = (path) => /^[^/]+\.hog$|\.mn3$/.test(path);
// Movies are the last on the disc, so that they are what a drive replacement can't reach if it stops at a real disc's size
const movieRank = (path) => /dolby1|intro/.test(path) ? 1 : /level1/.test(path) ? 2 : /^movies/.test(path) ? 3 : 0;

// Decides what goes on a disc. found: Map from path to Blob, program: {path: Blob}, made: Map with the .idx and .vq files,
// and the smaller versions of movies
function planImage(image, found, made, program, padded = true) {
  const start = image.format === 'gdi' ? 45000 : CDR.START;
  const cut = image.format === 'gdi' ? program['1ST_READ.BIN'] : program.scrambled;
  const files = [{ path: '1ST_READ.BIN', blob: cut }];
  for (const [path, blob] of Object.entries(program))
    if (PROGRAM_FILES.includes(path) || /^(data|netgames|online)\//.test(path)) files.push({ path, blob });
  const wanted = image.files.filter((p) => found.has(p));
  for (const p of wanted)
    for (const extra of [p + '.idx', p + '.vq']) if (made.has(extra)) files.push({ path: extra, blob: made.get(extra) });
  for (const p of wanted) files.push({ path: p, blob: found.get(p) });
  const lay = (list, padding) => layOut({ files: [...files, ...list], ipBin: program['IP.BIN'], start, padding });
  let movies = [], left = [], best = lay([]);
  if (best.sectors > image.limit) return { tooLarge: best.sectors - image.limit, left, ...best, start };
  // If not all movies fit, how many bytes there are for smaller versions of them. That has to be enough to look good.
  const sectorsOf = (list) => list.reduce((n, f) => n + Math.ceil(f.blob.size / SECTOR), 0);
  const all = [...new Set(image.movies)].filter((p) => found.has(p)).map((path) => ({ path, blob: found.get(path) })), whole = lay(all).sectors;
  const roomForMovies = (image.limit - whole + sectorsOf(all)) * SECTOR;
  const small = image.shrink && whole > image.limit && roomForMovies > sectorsOf(all) * SECTOR * 0.3;
  const movieBlob = (p) => small && made.get('small ' + p) || found.get(p);
  for (const p of new Set(image.movies)) {
    if (!found.has(p)) continue;
    const more = [...movies, { path: p, blob: movieBlob(p) }].sort((a, b) => movieRank(a.path) - movieRank(b.path));
    const trial = lay(more);
    if (trial.sectors <= image.limit) movies = more, best = trial;
    else left.push(p);
  }
  if (image.format === 'cdi' && padded) {
    const room = CDR.PADDED - CDR.START - best.sectors;
    if (room > 512) best = lay(movies, room);
  }
  return { ...best, left, start, tooLarge: 0, small: small ? { room: roomForMovies, movies: new Map(all.map((f) => [f.path, f.blob])) } : null };
}

const GDI_TEXT = '3\n1 0 4 2048 track01.iso 0\n2 750 0 2352 track02.raw 0\n3 45000 4 2048 track03.iso 0\n';
