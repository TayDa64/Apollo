/* ==========================================================================
   Apollo Radio — Interactive Stem Focus, Granular Tempo/Key & MIDI Piano Roll
   Pure browser Web Audio + SMF Type-1 MIDI Parser/Writer + ZIP + WAV Bounce.
   Zero external dependencies, zero trackers.
   ========================================================================== */
(function () {
  "use strict";

  const NOTE_NAMES = ["C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"];
  const DRUM_LABELS = {
    35: "Kick", 36: "Kick", 37: "Rim", 38: "Snare", 39: "Clap", 40: "Snare",
    41: "LowTom", 42: "CHat", 43: "Tom", 44: "PHat", 45: "MidTom", 46: "OHat",
    47: "Tom", 48: "HiTom", 49: "Crash", 50: "Tom", 51: "Ride", 53: "Bell", 54: "Tamb", 56: "Cowbell"
  };

  function midiNoteName(n) {
    const oct = Math.floor(n / 12) - 1;
    return NOTE_NAMES[((n % 12) + 12) % 12] + oct;
  }

  function transposeKeyLabel(keyStr, semitones) {
    if (!semitones) return keyStr;
    const m = String(keyStr || "").trim().match(/^([A-G][b#]?)\s*(.*)$/);
    if (!m) return keyStr + " (" + (semitones > 0 ? "+" : "") + semitones + "st)";
    const enharmonic = {
      C: 0, "C#": 1, Db: 1, D: 2, "D#": 3, Eb: 3, E: 4, F: 5, "F#": 6, Gb: 6,
      G: 7, "G#": 8, Ab: 8, A: 9, "A#": 10, Bb: 10, B: 11
    };
    const root = enharmonic[m[1]];
    if (root === undefined) return keyStr;
    const next = NOTE_NAMES[((root + semitones) % 12 + 12) % 12];
    return (next + (m[2] ? " " + m[2] : "")).trim();
  }

  function safeSlug(s) {
    return String(s || "apollo-remix").toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, "").slice(0, 48) || "apollo-remix";
  }

  /* ========================================================================
     1. Pure-JS Standard MIDI File (SMF Type 0 / Type 1) Parser & Writer
     ======================================================================== */
  function readVarLen(bytes, pos) {
    let val = 0;
    let i = pos;
    for (let k = 0; k < 4 && i < bytes.length; k++) {
      const b = bytes[i++];
      val = (val << 7) | (b & 0x7f);
      if ((b & 0x80) === 0) break;
    }
    return { value: val, next: i };
  }

  function writeVarLen(val) {
    let v = Math.max(0, Math.floor(val));
    const out = [v & 0x7f];
    v >>= 7;
    while (v > 0) {
      out.unshift((v & 0x7f) | 0x80);
      v >>= 7;
    }
    return out;
  }

  function parseMidi(bytes) {
    if (!(bytes instanceof Uint8Array) || bytes.length < 14) return null;
    if (bytes[0] !== 0x4d || bytes[1] !== 0x54 || bytes[2] !== 0x68 || bytes[3] !== 0x64) return null;
    const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const numTracks = dv.getUint16(10);
    const ticksPerBeat = dv.getUint16(12) || 480;
    let bpm = 90;
    let pos = 8 + dv.getUint32(4);
    const tracks = [];

    for (let t = 0; t < numTracks && pos + 8 <= bytes.length; t++) {
      const len = dv.getUint32(pos + 4);
      const end = Math.min(bytes.length, pos + 8 + len);
      let p = pos + 8;
      let tick = 0;
      let running = 0;
      let name = "";
      let channel = -1;
      let program = 0;
      const open = new Map();
      const notes = [];

      while (p < end) {
        const vl = readVarLen(bytes, p);
        tick += vl.value;
        p = vl.next;
        if (p >= end) break;
        let status = bytes[p];
        if (status < 0x80) {
          status = running;
        } else {
          p++;
          if (status < 0xf0) running = status;
        }
        if (status === 0xff) {
          const metaType = bytes[p++];
          const mLen = readVarLen(bytes, p);
          p = mLen.next;
          if (metaType === 0x03) {
            name = new TextDecoder().decode(bytes.subarray(p, p + mLen.value)).trim();
          } else if (metaType === 0x51 && mLen.value === 3) {
            const us = (bytes[p] << 16) | (bytes[p + 1] << 8) | bytes[p + 2];
            if (us > 0) bpm = Math.round(60000000 / us);
          }
          p += mLen.value;
        } else if (status === 0xf0 || status === 0xf7) {
          const sLen = readVarLen(bytes, p);
          p = sLen.next + sLen.value;
        } else {
          const cmd = status & 0xf0;
          const ch = status & 0x0f;
          if (channel < 0) channel = ch;
          if (cmd === 0xc0 || cmd === 0xd0) {
            const d1 = bytes[p++];
            if (cmd === 0xc0) program = d1;
          } else {
            const d1 = bytes[p++];
            const d2 = bytes[p++];
            if (cmd === 0x90 && d2 > 0) {
              open.set(ch + ":" + d1, { startTick: tick, pitch: d1, velocity: d2 });
            } else if (cmd === 0x80 || (cmd === 0x90 && d2 === 0)) {
              const key = ch + ":" + d1;
              const prev = open.get(key);
              if (prev) {
                open.delete(key);
                notes.push({
                  startTick: prev.startTick,
                  durationTick: Math.max(Math.round(ticksPerBeat / 4), tick - prev.startTick),
                  pitch: prev.pitch,
                  velocity: prev.velocity
                });
              }
            }
          }
        }
      }

      if (notes.length > 0) {
        const prefix = name.split(":")[0].toLowerCase().trim();
        let stemId = "keys";
        if (channel === 9 || prefix.includes("drum") || prefix.includes("timpani")) stemId = "drums";
        else if (prefix.includes("bass") || prefix.includes("cello")) stemId = "bass";
        else if (prefix.includes("key") || prefix.includes("rhodes") || prefix.includes("wurl") || prefix.includes("harp")) stemId = "keys";
        else if (prefix.includes("melodic") || prefix.includes("string") || prefix.includes("pad") || prefix.includes("lead") || prefix.includes("brass")) stemId = "melodic";
        tracks.push({
          id: stemId,
          label: name.includes(":") ? name.split(":").slice(1).join(":").trim() : (name || stemId.toUpperCase()),
          channel: channel >= 0 ? channel : (stemId === "drums" ? 9 : tracks.length),
          program,
          notes: notes.sort(function (a, b) { return a.startTick - b.startTick || a.pitch - b.pitch; })
        });
      }
      pos = end;
    }

    const totalTicks = Math.max(ticksPerBeat * 16, ...tracks.flatMap(function (tr) {
      return tr.notes.map(function (n) { return n.startTick + n.durationTick; });
    }));
    const loopBars = Math.max(1, Math.min(8, Math.round(totalTicks / (ticksPerBeat * 4)) || 4));
    return { ticksPerBeat, bpm, loopBars, totalTicks: loopBars * ticksPerBeat * 4, tracks };
  }

  function encodeMidi(model, targetBpm, transposeSemitones) {
    const tpb = model.ticksPerBeat || 480;
    const tempoUs = Math.max(200000, Math.min(2000000, Math.round(60000000 / Math.max(40, Math.min(240, targetBpm || model.bpm || 90)))));
    const chunks = [];

    function pushTrack(trackBytes) {
      const hdr = new Uint8Array(8 + trackBytes.length);
      hdr.set([0x4d, 0x54, 0x72, 0x6b], 0);
      const dv = new DataView(hdr.buffer);
      dv.setUint32(4, trackBytes.length);
      hdr.set(trackBytes, 8);
      chunks.push(hdr);
    }

    // Track 0: Meta (title, tempo, 4/4)
    const meta = [];
    const titleBytes = new TextEncoder().encode("Apollo Radio Remix");
    meta.push(0x00, 0xff, 0x03, ...writeVarLen(titleBytes.length), ...titleBytes);
    meta.push(0x00, 0xff, 0x51, 0x03, (tempoUs >> 16) & 0xff, (tempoUs >> 8) & 0xff, tempoUs & 0xff);
    meta.push(0x00, 0xff, 0x58, 0x04, 0x04, 0x02, 0x18, 0x08);
    meta.push(0x00, 0xff, 0x2f, 0x00);
    pushTrack(new Uint8Array(meta));

    for (const tr of model.tracks) {
      const ch = tr.id === "drums" ? 9 : (tr.channel & 0x0f);
      const shift = tr.id === "drums" ? 0 : (transposeSemitones || 0);
      const evs = [];
      for (const n of tr.notes) {
        const pitch = Math.max(0, Math.min(127, n.pitch + shift));
        const vel = Math.max(1, Math.min(127, Math.round(n.velocity || 96)));
        evs.push({ tick: Math.max(0, Math.round(n.startTick)), order: 1, bytes: [0x90 | ch, pitch, vel] });
        evs.push({ tick: Math.max(1, Math.round(n.startTick + n.durationTick)), order: 0, bytes: [0x80 | ch, pitch, 0] });
      }
      evs.sort(function (a, b) { return a.tick - b.tick || a.order - b.order; });
      const tb = [];
      const nm = new TextEncoder().encode(tr.id + ":" + (tr.label || tr.id));
      tb.push(0x00, 0xff, 0x03, ...writeVarLen(nm.length), ...nm);
      if (ch !== 9) tb.push(0x00, 0xc0 | ch, (tr.program || 0) & 0x7f);
      let prev = 0;
      for (const e of evs) {
        tb.push(...writeVarLen(e.tick - prev), ...e.bytes);
        prev = e.tick;
      }
      tb.push(0x00, 0xff, 0x2f, 0x00);
      pushTrack(new Uint8Array(tb));
    }

    const header = new Uint8Array(14);
    header.set([0x4d, 0x54, 0x68, 0x64], 0);
    const hdv = new DataView(header.buffer);
    hdv.setUint32(4, 6);
    hdv.setUint16(8, 1);
    hdv.setUint16(10, chunks.length);
    hdv.setUint16(12, tpb);

    const totalLen = header.length + chunks.reduce(function (s, c) { return s + c.length; }, 0);
    const out = new Uint8Array(totalLen);
    out.set(header, 0);
    let off = header.length;
    for (const c of chunks) {
      out.set(c, off);
      off += c.length;
    }
    return out;
  }

  /* ========================================================================
     2. Pure-JS Uncompressed ZIP Bundler (CRC-32 + PKZIP Store) & Stereo WAV
     ======================================================================== */
  const CRC_TABLE = (function () {
    const tbl = new Uint32Array(256);
    for (let i = 0; i < 256; i++) {
      let c = i;
      for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
      tbl[i] = c >>> 0;
    }
    return tbl;
  })();

  function crc32(bytes) {
    let c = 0xffffffff;
    for (let i = 0; i < bytes.length; i++) c = CRC_TABLE[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
    return (c ^ 0xffffffff) >>> 0;
  }

  function buildZip(files) {
    const enc = new TextEncoder();
    const localParts = [];
    const centralParts = [];
    let offset = 0;

    for (const f of files) {
      const nameBytes = enc.encode(f.name);
      const data = f.data instanceof Uint8Array ? f.data : new Uint8Array(f.data);
      const crc = crc32(data);

      const lh = new Uint8Array(30 + nameBytes.length);
      const ldv = new DataView(lh.buffer);
      ldv.setUint32(0, 0x04034b50, true);
      ldv.setUint16(4, 20, true);
      ldv.setUint16(6, 0, true);
      ldv.setUint16(8, 0, true);
      ldv.setUint32(14, crc, true);
      ldv.setUint32(18, data.length, true);
      ldv.setUint32(22, data.length, true);
      ldv.setUint16(26, nameBytes.length, true);
      lh.set(nameBytes, 30);
      localParts.push(lh, data);

      const cd = new Uint8Array(46 + nameBytes.length);
      const cdv = new DataView(cd.buffer);
      cdv.setUint32(0, 0x02014b50, true);
      cdv.setUint16(4, 20, true);
      cdv.setUint16(6, 20, true);
      cdv.setUint32(16, crc, true);
      cdv.setUint32(20, data.length, true);
      cdv.setUint32(24, data.length, true);
      cdv.setUint16(28, nameBytes.length, true);
      cdv.setUint32(42, offset, true);
      cd.set(nameBytes, 46);
      centralParts.push(cd);

      offset += lh.length + data.length;
    }

    const cdSize = centralParts.reduce(function (s, p) { return s + p.length; }, 0);
    const eocd = new Uint8Array(22);
    const edv = new DataView(eocd.buffer);
    edv.setUint32(0, 0x06054b50, true);
    edv.setUint16(8, files.length, true);
    edv.setUint16(10, files.length, true);
    edv.setUint32(12, cdSize, true);
    edv.setUint32(16, offset, true);

    return new Blob([...localParts, ...centralParts, eocd], { type: "application/zip" });
  }

  function encodeWav(audioBuffer) {
    const chs = Math.min(2, audioBuffer.numberOfChannels);
    const sr = audioBuffer.sampleRate;
    const len = audioBuffer.length;
    const dataBytes = len * chs * 2;
    const buf = new ArrayBuffer(44 + dataBytes);
    const dv = new DataView(buf);

    function str(off, s) {
      for (let i = 0; i < s.length; i++) dv.setUint8(off + i, s.charCodeAt(i));
    }
    str(0, "RIFF");
    dv.setUint32(4, 36 + dataBytes, true);
    str(8, "WAVE");
    str(12, "fmt ");
    dv.setUint32(16, 16, true);
    dv.setUint16(20, 1, true);
    dv.setUint16(22, chs, true);
    dv.setUint32(24, sr, true);
    dv.setUint32(28, sr * chs * 2, true);
    dv.setUint16(32, chs * 2, true);
    dv.setUint16(34, 16, true);
    str(36, "data");
    dv.setUint32(40, dataBytes, true);

    const chData = [];
    for (let c = 0; c < chs; c++) chData.push(audioBuffer.getChannelData(c));
    let off = 44;
    for (let i = 0; i < len; i++) {
      for (let c = 0; c < chs; c++) {
        const s = Math.max(-1, Math.min(1, chData[c][i]));
        dv.setInt16(off, s < 0 ? s * 0x8000 : s * 0x7fff, true);
        off += 2;
      }
    }
    return new Blob([buf], { type: "audio/wav" });
  }

  function triggerDownload(blob, filename) {
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(function () { URL.revokeObjectURL(url); }, 3000);
  }

  /* ========================================================================
     3. Warm Studio Polyphonic Synth Voices (Live MIDI Edit & Transpose)
     ======================================================================== */
  function createImpulseResponse(ctx, seconds, decay) {
    const len = Math.floor(ctx.sampleRate * seconds);
    const ir = ctx.createBuffer(2, len, ctx.sampleRate);
    for (let c = 0; c < 2; c++) {
      const data = ir.getChannelData(c);
      for (let i = 0; i < len; i++) {
        data[i] = (Math.random() * 2 - 1) * Math.pow(1 - i / len, decay);
      }
    }
    return ir;
  }

  function scheduleSynthNote(ctx, dest, stemId, pitch, velocity, startTime, durationSec) {
    const vel = Math.max(0.08, Math.min(1, (velocity || 90) / 127));
    const freq = 440 * Math.pow(2, (pitch - 69) / 12);
    const dur = Math.max(0.06, Math.min(2.8, durationSec || 0.25));

    if (stemId === "drums") {
      if (pitch === 35 || pitch === 36) {
        const osc = ctx.createOscillator();
        const g = ctx.createGain();
        osc.type = "sine";
        osc.frequency.setValueAtTime(145, startTime);
        osc.frequency.exponentialRampToValueAtTime(42, startTime + 0.13);
        g.gain.setValueAtTime(vel * 0.72, startTime);
        g.gain.exponentialRampToValueAtTime(0.001, startTime + 0.26);
        osc.connect(g);
        g.connect(dest);
        osc.start(startTime);
        osc.stop(startTime + 0.28);
      } else if (pitch === 38 || pitch === 39 || pitch === 40) {
        const noiseBuf = ctx.createBuffer(1, Math.floor(ctx.sampleRate * 0.18), ctx.sampleRate);
        const nd = noiseBuf.getChannelData(0);
        for (let i = 0; i < nd.length; i++) nd[i] = Math.random() * 2 - 1;
        const nSrc = ctx.createBufferSource();
        nSrc.buffer = noiseBuf;
        const bp = ctx.createBiquadFilter();
        bp.type = "bandpass";
        bp.frequency.value = 1850;
        const g = ctx.createGain();
        g.gain.setValueAtTime(vel * 0.34, startTime);
        g.gain.exponentialRampToValueAtTime(0.001, startTime + 0.17);
        nSrc.connect(bp);
        bp.connect(g);
        g.connect(dest);
        nSrc.start(startTime);
      } else {
        const noiseBuf = ctx.createBuffer(1, Math.floor(ctx.sampleRate * 0.08), ctx.sampleRate);
        const nd = noiseBuf.getChannelData(0);
        for (let i = 0; i < nd.length; i++) nd[i] = Math.random() * 2 - 1;
        const nSrc = ctx.createBufferSource();
        nSrc.buffer = noiseBuf;
        const hp = ctx.createBiquadFilter();
        hp.type = "highpass";
        hp.frequency.value = pitch === 46 || pitch === 51 ? 6500 : 8800;
        const g = ctx.createGain();
        g.gain.setValueAtTime(vel * 0.18, startTime);
        g.gain.exponentialRampToValueAtTime(0.001, startTime + (pitch === 46 ? 0.14 : 0.06));
        nSrc.connect(hp);
        hp.connect(g);
        g.connect(dest);
        nSrc.start(startTime);
      }
      return;
    }

    const g = ctx.createGain();
    const flt = ctx.createBiquadFilter();
    flt.type = "lowpass";

    if (stemId === "bass") {
      const osc = ctx.createOscillator();
      const sub = ctx.createOscillator();
      osc.type = "triangle";
      sub.type = "sine";
      osc.frequency.setValueAtTime(freq, startTime);
      sub.frequency.setValueAtTime(freq * 0.5, startTime);
      flt.frequency.setValueAtTime(Math.min(1200, freq * 4.5), startTime);
      g.gain.setValueAtTime(0.001, startTime);
      g.gain.linearRampToValueAtTime(vel * 0.42, startTime + 0.015);
      g.gain.exponentialRampToValueAtTime(vel * 0.22, startTime + dur * 0.7);
      g.gain.exponentialRampToValueAtTime(0.001, startTime + dur + 0.08);
      osc.connect(flt);
      sub.connect(flt);
      flt.connect(g);
      g.connect(dest);
      osc.start(startTime);
      sub.start(startTime);
      osc.stop(startTime + dur + 0.1);
      sub.stop(startTime + dur + 0.1);
    } else if (stemId === "keys") {
      // Warm Rhodes-style electric piano (fundamental + tine harmonic)
      const osc = ctx.createOscillator();
      const tine = ctx.createOscillator();
      const tineGain = ctx.createGain();
      osc.type = "sine";
      tine.type = "triangle";
      osc.frequency.setValueAtTime(freq, startTime);
      tine.frequency.setValueAtTime(freq * 2, startTime);
      tineGain.gain.setValueAtTime(vel * 0.14, startTime);
      tineGain.gain.exponentialRampToValueAtTime(0.001, startTime + 0.22);
      flt.frequency.setValueAtTime(3400, startTime);
      g.gain.setValueAtTime(0.001, startTime);
      g.gain.linearRampToValueAtTime(vel * 0.26, startTime + 0.012);
      g.gain.exponentialRampToValueAtTime(vel * 0.10, startTime + dur);
      g.gain.exponentialRampToValueAtTime(0.001, startTime + dur + 0.18);
      osc.connect(flt);
      tine.connect(tineGain);
      tineGain.connect(flt);
      flt.connect(g);
      g.connect(dest);
      osc.start(startTime);
      tine.start(startTime);
      osc.stop(startTime + dur + 0.2);
      tine.stop(startTime + dur + 0.2);
    } else {
      // Lush detuned strings / pad voice
      const o1 = ctx.createOscillator();
      const o2 = ctx.createOscillator();
      o1.type = "sawtooth";
      o2.type = "triangle";
      o1.frequency.setValueAtTime(freq * 0.997, startTime);
      o2.frequency.setValueAtTime(freq * 1.003, startTime);
      flt.frequency.setValueAtTime(1950, startTime);
      g.gain.setValueAtTime(0.001, startTime);
      g.gain.linearRampToValueAtTime(vel * 0.14, startTime + Math.min(0.14, dur * 0.35));
      g.gain.exponentialRampToValueAtTime(0.001, startTime + dur + 0.28);
      o1.connect(flt);
      o2.connect(flt);
      flt.connect(g);
      g.connect(dest);
      o1.start(startTime);
      o2.start(startTime);
      o1.stop(startTime + dur + 0.3);
      o2.stop(startTime + dur + 0.3);
    }
  }

  /* ========================================================================
     4. Interactive Remix Workbench Modal Controller
     ======================================================================== */
  function createWorkbench() {
    const modal = document.getElementById("remix-workbench");
    if (!modal) return null;

    const RADIO_API = (window.APOLLO_CONFIG && window.APOLLO_CONFIG.radioApiBaseUrl) || "https://radio-api.likulabs.com";
    const els = {
      title: document.getElementById("wb-title"),
      sub: document.getElementById("wb-sub"),
      parentBadge: document.getElementById("wb-parent-badge"),
      closeBtn: document.getElementById("wb-close-btn"),
      playBtn: document.getElementById("wb-play-btn"),
      clock: document.getElementById("wb-clock"),
      progress: document.getElementById("wb-progress"),
      bpmSlider: document.getElementById("wb-bpm-slider"),
      bpmLabel: document.getElementById("wb-bpm-label"),
      transposeDown: document.getElementById("wb-tr-down"),
      transposeUp: document.getElementById("wb-tr-up"),
      transposeLabel: document.getElementById("wb-tr-label"),
      keyLabel: document.getElementById("wb-key-label"),
      filterSlider: document.getElementById("wb-filter-slider"),
      filterLabel: document.getElementById("wb-filter-label"),
      reverbSlider: document.getElementById("wb-reverb-slider"),
      reverbLabel: document.getElementById("wb-reverb-label"),
      resetMixBtn: document.getElementById("wb-reset-btn"),
      stemsHost: document.getElementById("wb-stems-host"),
      midiSection: document.getElementById("wb-midi-section"),
      midiTabs: document.getElementById("wb-midi-tabs"),
      midiCanvas: document.getElementById("wb-piano-canvas"),
      midiHint: document.getElementById("wb-midi-hint"),
      midiVelocity: document.getElementById("wb-midi-vel"),
      midiResetBtn: document.getElementById("wb-midi-reset"),
      dlMidiBtn: document.getElementById("wb-dl-midi"),
      dlZipBtn: document.getElementById("wb-dl-zip"),
      dlWavBtn: document.getElementById("wb-dl-wav"),
      pubToggleBtn: document.getElementById("wb-pub-toggle"),
      pubForm: document.getElementById("wb-pub-form"),
      pubTitle: document.getElementById("wb-pub-title"),
      pubNotes: document.getElementById("wb-pub-notes"),
      pubStatus: document.getElementById("wb-pub-status"),
      remixesList: document.getElementById("wb-remixes-list"),
      statusLine: document.getElementById("wb-status")
    };

    const state = {
      open: false,
      loading: false,
      kit: null,
      baseBpm: 90,
      targetBpm: 90,
      transpose: 0,
      masterFilterHz: 18000,
      reverbWet: 0.14,
      stems: [], // { id, label, color, peaks, streamUrl, rawBytes, buffer, active, solo, gain, filterHz, mode: 'audio'|'midi' }
      midiOrig: null,
      midiModel: null,
      activeMidiTrackId: "keys",
      playing: false,
      ctx: null,
      masterGain: null,
      masterFilter: null,
      reverbConvolver: null,
      reverbGain: null,
      stemNodes: {}, // id -> { src, gain, filter }
      startCtxTime: 0,
      loopDurationBase: 11.4286,
      rafId: 0,
      midiTimerId: 0,
      lastSchedStep: -1,
      onPublishedCallback: null
    };

    function setStatus(msg) {
      if (els.statusLine) els.statusLine.textContent = msg;
    }

    function ensureAudioCtx() {
      if (!state.ctx) {
        const AC = window.AudioContext || window.webkitAudioContext;
        if (!AC) return null;
        state.ctx = new AC();
        state.masterFilter = state.ctx.createBiquadFilter();
        state.masterFilter.type = "lowpass";
        state.masterFilter.frequency.value = state.masterFilterHz;

        state.masterGain = state.ctx.createGain();
        state.masterGain.gain.value = 0.95;

        state.reverbConvolver = state.ctx.createConvolver();
        state.reverbConvolver.buffer = createImpulseResponse(state.ctx, 1.8, 2.6);
        state.reverbGain = state.ctx.createGain();
        state.reverbGain.gain.value = state.reverbWet;

        state.masterFilter.connect(state.masterGain);
        state.masterFilter.connect(state.reverbConvolver);
        state.reverbConvolver.connect(state.reverbGain);
        state.reverbGain.connect(state.masterGain);
        state.masterGain.connect(state.ctx.destination);
      }
      if (state.ctx.state === "suspended") state.ctx.resume().catch(function () {});
      return state.ctx;
    }

    function stopPlayback() {
      state.playing = false;
      if (state.rafId) cancelAnimationFrame(state.rafId);
      if (state.midiTimerId) clearInterval(state.midiTimerId);
      state.rafId = 0;
      state.midiTimerId = 0;
      state.lastSchedStep = -1;
      for (const k of Object.keys(state.stemNodes)) {
        try { state.stemNodes[k].src.stop(); } catch (_) {}
        try { state.stemNodes[k].src.disconnect(); } catch (_) {}
      }
      state.stemNodes = {};
      if (els.playBtn) els.playBtn.textContent = "\u25B6 Play Remix Mix";
      drawPianoRoll(-1);
    }

    function anySolo() {
      return state.stems.some(function (s) { return s.solo; });
    }

    function stemAudible(st) {
      if (!st.active) return false;
      return anySolo() ? st.solo : true;
    }

    function updateLiveNodes() {
      const rate = state.targetBpm / (state.baseBpm || 90);
      const now = state.ctx ? state.ctx.currentTime : 0;
      if (state.masterFilter) state.masterFilter.frequency.setTargetAtTime(state.masterFilterHz, now, 0.02);
      if (state.reverbGain) state.reverbGain.gain.setTargetAtTime(state.reverbWet, now, 0.03);

      for (const st of state.stems) {
        const node = state.stemNodes[st.id];
        if (!node) continue;
        const audible = stemAudible(st) && st.mode === "audio";
        node.gain.gain.setTargetAtTime(audible ? st.gain : 0, now, 0.02);
        node.filter.frequency.setTargetAtTime(st.filterHz, now, 0.02);
        try { node.src.playbackRate.setTargetAtTime(rate, now, 0.02); } catch (_) {}
      }
    }

    function currentLoopPhase() {
      if (!state.playing || !state.ctx) return 0;
      const loopDur = state.loopDurationBase * (state.baseBpm / state.targetBpm);
      if (loopDur <= 0) return 0;
      return (((state.ctx.currentTime - state.startCtxTime) % loopDur) + loopDur) % loopDur / loopDur;
    }

    function startPlayback() {
      const ctx = ensureAudioCtx();
      if (!ctx) return;
      stopPlayback();

      // Pause main radio mini-player if playing so audio never collides
      if (typeof window.APOLLO_RADIO_PAUSE === "function") {
        window.APOLLO_RADIO_PAUSE();
      }

      const rate = state.targetBpm / (state.baseBpm || 90);
      const startAt = ctx.currentTime + 0.05;
      state.startCtxTime = startAt;
      state.playing = true;
      state.lastSchedStep = -1;

      for (const st of state.stems) {
        if (!st.buffer) continue;
        const src = ctx.createBufferSource();
        src.buffer = st.buffer;
        src.loop = true;
        src.playbackRate.value = rate;

        const flt = ctx.createBiquadFilter();
        flt.type = "lowpass";
        flt.frequency.value = st.filterHz;

        const g = ctx.createGain();
        g.gain.value = (stemAudible(st) && st.mode === "audio") ? st.gain : 0;

        src.connect(flt);
        flt.connect(g);
        g.connect(state.masterFilter);
        src.start(startAt);
        state.stemNodes[st.id] = { src, filter: flt, gain: g };
      }

      // MIDI Synth Scheduler for any lane in 'midi' mode (edited notes or key-transposed!)
      const totalSteps = (state.midiModel ? state.midiModel.loopBars : 4) * 16;
      state.midiTimerId = setInterval(function () {
        if (!state.playing || !state.midiModel || !state.ctx) return;
        const phase = currentLoopPhase();
        const step = Math.floor(phase * totalSteps) % totalSteps;
        if (step === state.lastSchedStep) return;
        state.lastSchedStep = step;

        const stepSec = 60 / state.targetBpm / 4;
        const tpb = state.midiModel.ticksPerBeat || 480;
        const stepTicks = tpb / 4;
        const tickStart = step * stepTicks;
        const tickEnd = (step + 1) * stepTicks;

        for (const tr of state.midiModel.tracks) {
          const st = state.stems.find(function (s) { return s.id === tr.id; });
          if (!st || !stemAudible(st) || st.mode !== "midi") continue;
          const shift = tr.id === "drums" ? 0 : state.transpose;
          for (const n of tr.notes) {
            if (n.startTick >= tickStart && n.startTick < tickEnd) {
              const durSec = Math.max(0.08, (n.durationTick / tpb) * (60 / state.targetBpm));
              const voiceGain = state.ctx.createGain();
              voiceGain.gain.value = st.gain;
              const voiceFlt = state.ctx.createBiquadFilter();
              voiceFlt.type = "lowpass";
              voiceFlt.frequency.value = st.filterHz;
              voiceFlt.connect(voiceGain);
              voiceGain.connect(state.masterFilter);
              scheduleSynthNote(state.ctx, voiceFlt, tr.id, n.pitch + shift, n.velocity, state.ctx.currentTime + 0.015, durSec);
            }
          }
        }
      }, 22);

      if (els.playBtn) els.playBtn.textContent = "\u23F8 Pause Remix";

      function tickUI() {
        if (!state.playing) return;
        const ph = currentLoopPhase();
        const bars = state.midiModel ? state.midiModel.loopBars : 4;
        const totalBeats = bars * 4;
        const curBeat = Math.floor(ph * totalBeats);
        const bar = Math.floor(curBeat / 4) + 1;
        const beat = (curBeat % 4) + 1;
        if (els.clock) els.clock.textContent = "Bar " + bar + " \u00B7 Beat " + beat + " / " + bars + " Bars";
        if (els.progress) els.progress.style.width = (ph * 100).toFixed(1) + "%";

        // Highlight active bar pulse in stem waveforms
        const barIdx = Math.floor(ph * 24) % 24;
        modal.querySelectorAll(".wb-wave").forEach(function (waveEl) {
          const barsEls = waveEl.children;
          for (let i = 0; i < barsEls.length; i++) {
            barsEls[i].classList.toggle("is-head", i === barIdx);
          }
        });
        drawPianoRoll(ph);
        state.rafId = requestAnimationFrame(tickUI);
      }
      state.rafId = requestAnimationFrame(tickUI);
    }

    function updateMasterReadouts() {
      if (els.bpmLabel) els.bpmLabel.textContent = state.targetBpm + " BPM";
      if (els.bpmSlider) els.bpmSlider.value = String(state.targetBpm);
      if (els.transposeLabel) {
        els.transposeLabel.textContent = (state.transpose > 0 ? "+" : "") + state.transpose + " st";
      }
      if (els.keyLabel && state.kit) {
        els.keyLabel.textContent = transposeKeyLabel(state.kit.track.musicalKey, state.transpose);
      }
      if (els.filterLabel) {
        els.filterLabel.textContent = state.masterFilterHz >= 1000
          ? (state.masterFilterHz / 1000).toFixed(1) + " kHz"
          : Math.round(state.masterFilterHz) + " Hz";
      }
      if (els.reverbLabel) els.reverbLabel.textContent = Math.round(state.reverbWet * 100) + "%";
    }

    function renderStems() {
      if (!els.stemsHost) return;
      const hasSolo = anySolo();
      els.stemsHost.innerHTML = state.stems
        .map(function (st) {
          const audible = stemAudible(st);
          const peaks = Array.isArray(st.peaks) && st.peaks.length ? st.peaks : [55, 72, 48, 86, 60, 44, 78, 66, 52, 90, 62, 48, 70, 56, 82, 46, 68, 76, 54, 88, 62, 50, 74, 60];
          const barsHtml = peaks
            .map(function (p) {
              return '<span class="wb-wave-bar" style="height:' + Math.max(16, Math.min(100, p)) + '%"></span>';
            })
            .join("");
          const hasMidiTrack = state.midiModel && state.midiModel.tracks.some(function (t) { return t.id === st.id; });
          return (
            '<div class="wb-stem-lane wb-tone-' + st.color + (audible ? "" : " is-muted") + (st.solo ? " is-solo" : "") + '" data-stem-id="' + st.id + '">' +
            '<div class="wb-stem-top">' +
            '<button type="button" class="wb-stem-check" data-stem-toggle="' + st.id + '" aria-pressed="' + String(st.active) + '" title="Toggle stem">' + (st.active ? "\u2713" : "") + "</button>" +
            '<div class="wb-stem-meta">' +
            '<div class="wb-stem-name">' + st.label + "</div>" +
            '<div class="wb-stem-state">' + (st.solo ? "Soloed" : audible ? (st.mode === "midi" ? "MIDI Synth Live" : "FluidR3 Studio Stem") : (hasSolo ? "Dimmed by Solo" : "Muted")) + "</div>" +
            "</div>" +
            '<div class="wb-wave" aria-hidden="true">' + barsHtml + "</div>" +
            '<div class="wb-stem-btns">' +
            (hasMidiTrack
              ? '<button type="button" class="wb-chip-btn' + (st.mode === "midi" ? " is-active" : "") + '" data-stem-mode="' + st.id + '" title="Switch between original FluidSynth audio stem and live editable MIDI synth">' + (st.mode === "midi" ? "MIDI" : "Audio") + "</button>"
              : "") +
            '<button type="button" class="wb-solo-btn' + (st.solo ? " is-active" : "") + '" data-stem-solo="' + st.id + '" aria-pressed="' + String(st.solo) + '" title="Solo stem">S</button>' +
            "</div>" +
            "</div>" +
            '<div class="wb-stem-sliders">' +
            '<label class="wb-mini-ctrl"><span>Level <strong data-gain-read="' + st.id + '">' + Math.round(st.gain * 100) + '%</strong></span>' +
            '<input type="range" min="0" max="130" value="' + Math.round(st.gain * 100) + '" data-stem-gain="' + st.id + '" /></label>' +
            '<label class="wb-mini-ctrl"><span>Tone <strong data-flt-read="' + st.id + '">' + (st.filterHz >= 1000 ? (st.filterHz / 1000).toFixed(1) + "k" : st.filterHz) + '</strong></span>' +
            '<input type="range" min="400" max="16000" step="100" value="' + st.filterHz + '" data-stem-flt="' + st.id + '" /></label>' +
            "</div>" +
            "</div>"
          );
        })
        .join("");

      els.stemsHost.querySelectorAll("[data-stem-toggle]").forEach(function (btn) {
        btn.addEventListener("click", function () {
          const st = state.stems.find(function (s) { return s.id === btn.dataset.stemToggle; });
          if (!st) return;
          st.active = !st.active;
          if (!st.active) st.solo = false;
          updateLiveNodes();
          renderStems();
        });
      });

      els.stemsHost.querySelectorAll("[data-stem-solo]").forEach(function (btn) {
        btn.addEventListener("click", function () {
          const st = state.stems.find(function (s) { return s.id === btn.dataset.stemSolo; });
          if (!st) return;
          st.solo = !st.solo;
          if (st.solo) st.active = true;
          updateLiveNodes();
          renderStems();
        });
      });

      els.stemsHost.querySelectorAll("[data-stem-mode]").forEach(function (btn) {
        btn.addEventListener("click", function () {
          const st = state.stems.find(function (s) { return s.id === btn.dataset.stemMode; });
          if (!st) return;
          st.mode = st.mode === "audio" ? "midi" : "audio";
          updateLiveNodes();
          renderStems();
        });
      });

      els.stemsHost.querySelectorAll("[data-stem-gain]").forEach(function (inp) {
        inp.addEventListener("input", function () {
          const st = state.stems.find(function (s) { return s.id === inp.dataset.stemGain; });
          if (!st) return;
          st.gain = Number(inp.value) / 100;
          const r = els.stemsHost.querySelector('[data-gain-read="' + st.id + '"]');
          if (r) r.textContent = inp.value + "%";
          updateLiveNodes();
        });
      });

      els.stemsHost.querySelectorAll("[data-stem-flt]").forEach(function (inp) {
        inp.addEventListener("input", function () {
          const st = state.stems.find(function (s) { return s.id === inp.dataset.stemFlt; });
          if (!st) return;
          st.filterHz = Number(inp.value);
          const r = els.stemsHost.querySelector('[data-flt-read="' + st.id + '"]');
          if (r) r.textContent = st.filterHz >= 1000 ? (st.filterHz / 1000).toFixed(1) + "k" : String(st.filterHz);
          updateLiveNodes();
        });
      });
    }

    /* ----------------------------------------------------------------------
       Interactive MIDI Piano-Roll Canvas (Add / Remove / Audition Notes)
       ---------------------------------------------------------------------- */
    function getActiveMidiTrack() {
      if (!state.midiModel || !state.midiModel.tracks.length) return null;
      return state.midiModel.tracks.find(function (t) { return t.id === state.activeMidiTrackId; }) || state.midiModel.tracks[0];
    }

    function getTrackPitchRows(tr) {
      if (!tr) return [];
      if (tr.id === "drums") {
        const set = new Set([36, 38, 42, 46, 49, 51]);
        tr.notes.forEach(function (n) { set.add(n.pitch); });
        return Array.from(set).sort(function (a, b) { return b - a; }).slice(0, 12);
      }
      const pitches = tr.notes.map(function (n) { return n.pitch; });
      const minP = pitches.length ? Math.max(24, Math.min(...pitches) - 2) : 48;
      const maxP = pitches.length ? Math.min(96, Math.max(...pitches) + 2) : 72;
      const span = Math.min(20, Math.max(12, maxP - minP + 1));
      const top = Math.min(96, minP + span - 1);
      const rows = [];
      for (let p = top; p >= top - span + 1; p--) rows.push(p);
      return rows;
    }

    function drawPianoRoll(playPhase) {
      const canvas = els.midiCanvas;
      if (!canvas) return;
      const tr = getActiveMidiTrack();
      const ctx2d = canvas.getContext("2d");
      if (!ctx2d) return;

      const dpr = Math.min(2, window.devicePixelRatio || 1);
      const cssW = canvas.clientWidth || 720;
      const cssH = 224;
      if (canvas.width !== Math.round(cssW * dpr) || canvas.height !== Math.round(cssH * dpr)) {
        canvas.width = Math.round(cssW * dpr);
        canvas.height = Math.round(cssH * dpr);
      }
      ctx2d.setTransform(dpr, 0, 0, dpr, 0, 0);

      const isDark = document.documentElement.dataset.resolvedTheme === "dark";
      ctx2d.fillStyle = isDark ? "#131C1B" : "#F5FAF7";
      ctx2d.fillRect(0, 0, cssW, cssH);

      if (!tr) {
        ctx2d.fillStyle = isDark ? "#9DB3AE" : "#586F6A";
        ctx2d.font = "13px system-ui, sans-serif";
        ctx2d.fillText("No MIDI track attached — upload a .mid file to unlock note editing.", 20, cssH / 2);
        return;
      }

      const rows = getTrackPitchRows(tr);
      const gutter = 54;
      const bars = state.midiModel.loopBars || 4;
      const steps = bars * 16;
      const gridW = cssW - gutter;
      const rowH = cssH / Math.max(1, rows.length);
      const stepW = gridW / steps;
      const shift = tr.id === "drums" ? 0 : state.transpose;

      // Grid rows + pitch labels
      for (let r = 0; r < rows.length; r++) {
        const y = r * rowH;
        const p = rows[r];
        const isBlack = [1, 3, 6, 8, 10].includes((p + shift) % 12);
        ctx2d.fillStyle = isDark
          ? (isBlack ? "rgba(255,255,255,0.03)" : "rgba(255,255,255,0.06)")
          : (isBlack ? "rgba(19,44,38,0.045)" : "rgba(255,255,255,0.75)");
        ctx2d.fillRect(gutter, y, gridW, rowH - 1);

        ctx2d.fillStyle = isDark ? "#1A2625" : "#E5EFEA";
        ctx2d.fillRect(0, y, gutter - 1, rowH - 1);
        ctx2d.fillStyle = isDark ? "#C6D9D4" : "#2D423D";
        ctx2d.font = "600 10px ui-monospace, monospace";
        const lbl = tr.id === "drums" ? (DRUM_LABELS[p] || ("D" + p)) : midiNoteName(p + shift);
        ctx2d.fillText(lbl, 6, y + Math.min(rowH - 3, rowH * 0.72));
      }

      // Vertical bar & beat guides
      for (let s = 0; s <= steps; s++) {
        const x = gutter + s * stepW;
        ctx2d.strokeStyle = (s % 16 === 0)
          ? (isDark ? "rgba(255,255,255,0.22)" : "rgba(19,44,38,0.22)")
          : (s % 4 === 0)
            ? (isDark ? "rgba(255,255,255,0.10)" : "rgba(19,44,38,0.10)")
            : (isDark ? "rgba(255,255,255,0.04)" : "rgba(19,44,38,0.04)");
        ctx2d.beginPath();
        ctx2d.moveTo(x, 0);
        ctx2d.lineTo(x, cssH);
        ctx2d.stroke();
      }

      // Notes
      const colorMap = {
        drums: "#136B58",
        bass: "#1B6485",
        keys: "#B46E12",
        melodic: "#6D46B8"
      };
      const tpb = state.midiModel.ticksPerBeat || 480;
      const stepTicks = tpb / 4;
      const fillBase = colorMap[tr.id] || "#136B58";

      for (const n of tr.notes) {
        const rowIdx = rows.indexOf(n.pitch);
        if (rowIdx < 0) continue;
        const x = gutter + (n.startTick / stepTicks) * stepW;
        const w = Math.max(stepW * 0.78, (n.durationTick / stepTicks) * stepW - 1.5);
        const y = rowIdx * rowH + 1.5;
        const h = Math.max(5, rowH - 3.5);
        ctx2d.fillStyle = fillBase;
        ctx2d.globalAlpha = 0.55 + 0.45 * Math.min(1, (n.velocity || 96) / 127);
        ctx2d.beginPath();
        ctx2d.roundRect(x, y, w, h, 3);
        ctx2d.fill();
        ctx2d.globalAlpha = 1;
      }

      // Live playhead cursor
      if (playPhase >= 0) {
        const px = gutter + playPhase * gridW;
        ctx2d.strokeStyle = isDark ? "#5EEAD4" : "#0F5647";
        ctx2d.lineWidth = 2;
        ctx2d.beginPath();
        ctx2d.moveTo(px, 0);
        ctx2d.lineTo(px, cssH);
        ctx2d.stroke();
        ctx2d.lineWidth = 1;
      }
    }

    function renderMidiTabs() {
      if (!els.midiTabs || !els.midiSection) return;
      if (!state.midiModel || !state.midiModel.tracks.length) {
        els.midiSection.hidden = true;
        return;
      }
      els.midiSection.hidden = false;
      els.midiTabs.innerHTML = state.midiModel.tracks
        .map(function (t) {
          return (
            '<button type="button" class="wb-midi-tab' + (t.id === state.activeMidiTrackId ? " is-active" : "") + '" data-midi-tab="' + t.id + '">' +
            t.label + ' <span class="mono">(' + t.notes.length + ")</span></button>"
          );
        })
        .join("");

      els.midiTabs.querySelectorAll("[data-midi-tab]").forEach(function (btn) {
        btn.addEventListener("click", function () {
          state.activeMidiTrackId = btn.dataset.midiTab;
          renderMidiTabs();
          drawPianoRoll(state.playing ? currentLoopPhase() : -1);
        });
      });
    }

    if (els.midiCanvas) {
      els.midiCanvas.addEventListener("click", function (ev) {
        const tr = getActiveMidiTrack();
        if (!tr || !state.midiModel) return;
        const rect = els.midiCanvas.getBoundingClientRect();
        const x = ev.clientX - rect.left;
        const y = ev.clientY - rect.top;
        const gutter = 54;
        if (x < gutter) return;

        const rows = getTrackPitchRows(tr);
        const bars = state.midiModel.loopBars || 4;
        const steps = bars * 16;
        const stepW = (rect.width - gutter) / steps;
        const rowH = rect.height / Math.max(1, rows.length);
        const step = Math.max(0, Math.min(steps - 1, Math.floor((x - gutter) / stepW)));
        const rowIdx = Math.max(0, Math.min(rows.length - 1, Math.floor(y / rowH)));
        const pitch = rows[rowIdx];
        const tpb = state.midiModel.ticksPerBeat || 480;
        const stepTicks = tpb / 4;
        const clickTick = step * stepTicks;

        // Toggle: remove if clicking an existing note, else add a clean note & audition it!
        const existingIdx = tr.notes.findIndex(function (n) {
          return n.pitch === pitch && clickTick >= n.startTick - stepTicks * 0.2 && clickTick < n.startTick + n.durationTick;
        });

        if (existingIdx >= 0) {
          tr.notes.splice(existingIdx, 1);
          setStatus("Removed " + (tr.id === "drums" ? (DRUM_LABELS[pitch] || "Drum") : midiNoteName(pitch + state.transpose)) + " — lane switched to live MIDI Synth.");
        } else {
          const vel = Number((els.midiVelocity && els.midiVelocity.value) || 96);
          const durTicks = tr.id === "drums" ? stepTicks : stepTicks * 2;
          tr.notes.push({ startTick: clickTick, durationTick: durTicks, pitch, velocity: vel });
          tr.notes.sort(function (a, b) { return a.startTick - b.startTick || a.pitch - b.pitch; });

          const ctx = ensureAudioCtx();
          if (ctx) {
            const shift = tr.id === "drums" ? 0 : state.transpose;
            scheduleSynthNote(ctx, state.masterFilter, tr.id, pitch + shift, vel, ctx.currentTime + 0.01, 0.35);
          }
          setStatus("Added " + (tr.id === "drums" ? (DRUM_LABELS[pitch] || "Drum") : midiNoteName(pitch + state.transpose)) + " — lane switched to live MIDI Synth.");
        }

        // Automatically switch this lane to live MIDI Synth so the user hears their note edit right away!
        const lane = state.stems.find(function (s) { return s.id === tr.id; });
        if (lane && lane.mode !== "midi") {
          lane.mode = "midi";
          updateLiveNodes();
          renderStems();
        }
        renderMidiTabs();
        drawPianoRoll(state.playing ? currentLoopPhase() : -1);
      });
    }

    /* ----------------------------------------------------------------------
       OfflineAudioContext Bounce (Stereo WAV for Download or Remix Publish)
       ---------------------------------------------------------------------- */
    async function bounceCustomMixWav() {
      const sr = 44100;
      const loopDur = state.loopDurationBase * (state.baseBpm / state.targetBpm);
      const offCtx = new OfflineAudioContext(2, Math.max(sr, Math.ceil(loopDur * sr)), sr);

      const mFlt = offCtx.createBiquadFilter();
      mFlt.type = "lowpass";
      mFlt.frequency.value = state.masterFilterHz;
      const mGain = offCtx.createGain();
      mGain.gain.value = 0.92;
      mFlt.connect(mGain);
      if (state.reverbWet > 0.02) {
        const conv = offCtx.createConvolver();
        conv.buffer = createImpulseResponse(offCtx, 1.5, 2.8);
        const rGain = offCtx.createGain();
        rGain.gain.value = state.reverbWet;
        mFlt.connect(conv);
        conv.connect(rGain);
        rGain.connect(mGain);
      }
      mGain.connect(offCtx.destination);

      const rate = state.targetBpm / (state.baseBpm || 90);
      for (const st of state.stems) {
        if (!stemAudible(st)) continue;
        if (st.mode === "audio" && st.buffer) {
          const src = offCtx.createBufferSource();
          src.buffer = st.buffer;
          src.playbackRate.value = rate;
          const flt = offCtx.createBiquadFilter();
          flt.type = "lowpass";
          flt.frequency.value = st.filterHz;
          const g = offCtx.createGain();
          g.gain.value = st.gain;
          src.connect(flt);
          flt.connect(g);
          g.connect(mFlt);
          src.start(0);
        } else if (st.mode === "midi" && state.midiModel) {
          const tr = state.midiModel.tracks.find(function (t) { return t.id === st.id; });
          if (!tr) continue;
          const tpb = state.midiModel.ticksPerBeat || 480;
          const secPerTick = 60 / state.targetBpm / tpb;
          const shift = tr.id === "drums" ? 0 : state.transpose;
          const flt = offCtx.createBiquadFilter();
          flt.type = "lowpass";
          flt.frequency.value = st.filterHz;
          const g = offCtx.createGain();
          g.gain.value = st.gain;
          flt.connect(g);
          g.connect(mFlt);
          for (const n of tr.notes) {
            scheduleSynthNote(offCtx, flt, tr.id, n.pitch + shift, n.velocity, n.startTick * secPerTick, n.durationTick * secPerTick);
          }
        }
      }

      const rendered = await offCtx.startRendering();
      return encodeWav(rendered);
    }

    function buildRecipeObject() {
      return {
        schema: "apollo_remix_recipe_v1",
        sourceTrackId: state.kit ? state.kit.track.id : null,
        sourceTitle: state.kit ? state.kit.track.title : "",
        sourceCreator: state.kit ? state.kit.track.creatorName : "",
        baseBpm: state.baseBpm,
        targetBpm: state.targetBpm,
        transposeSemitones: state.transpose,
        musicalKey: state.kit ? transposeKeyLabel(state.kit.track.musicalKey, state.transpose) : "",
        masterFilterHz: state.masterFilterHz,
        reverbWet: state.reverbWet,
        stems: state.stems.map(function (s) {
          return { id: s.id, label: s.label, active: s.active, solo: s.solo, gain: s.gain, filterHz: s.filterHz, mode: s.mode };
        })
      };
    }

    /* ----------------------------------------------------------------------
       Wire Controls
       ---------------------------------------------------------------------- */
    function closeModal() {
      stopPlayback();
      state.open = false;
      modal.hidden = true;
      document.body.classList.remove("wb-open");
    }

    if (els.closeBtn) els.closeBtn.addEventListener("click", closeModal);
    modal.addEventListener("click", function (ev) {
      if (ev.target === modal) closeModal();
    });
    document.addEventListener("keydown", function (ev) {
      if (ev.key === "Escape" && state.open) {
        ev.preventDefault();
        closeModal();
      }
    });

    if (els.playBtn) {
      els.playBtn.addEventListener("click", function () {
        if (state.loading) return;
        if (state.playing) stopPlayback();
        else startPlayback();
      });
    }

    if (els.bpmSlider) {
      els.bpmSlider.addEventListener("input", function () {
        state.targetBpm = Number(els.bpmSlider.value);
        updateMasterReadouts();
        updateLiveNodes();
      });
    }

    function adjustTranspose(delta) {
      state.transpose = Math.max(-6, Math.min(6, state.transpose + delta));
      // When transposing away from 0, switch pitched lanes with MIDI to live MIDI Synth so pitch changes cleanly in lockstep!
      if (state.midiModel) {
        for (const st of state.stems) {
          if (st.id !== "drums" && state.midiModel.tracks.some(function (t) { return t.id === st.id; })) {
            st.mode = state.transpose !== 0 ? "midi" : "audio";
          }
        }
      }
      updateMasterReadouts();
      updateLiveNodes();
      renderStems();
      drawPianoRoll(state.playing ? currentLoopPhase() : -1);
    }

    if (els.transposeDown) els.transposeDown.addEventListener("click", function () { adjustTranspose(-1); });
    if (els.transposeUp) els.transposeUp.addEventListener("click", function () { adjustTranspose(1); });

    if (els.filterSlider) {
      els.filterSlider.addEventListener("input", function () {
        state.masterFilterHz = Number(els.filterSlider.value);
        updateMasterReadouts();
        updateLiveNodes();
      });
    }
    if (els.reverbSlider) {
      els.reverbSlider.addEventListener("input", function () {
        state.reverbWet = Number(els.reverbSlider.value) / 100;
        updateMasterReadouts();
        updateLiveNodes();
      });
    }

    if (els.resetMixBtn) {
      els.resetMixBtn.addEventListener("click", function () {
        state.targetBpm = state.baseBpm;
        state.transpose = 0;
        state.masterFilterHz = 18000;
        state.reverbWet = 0.14;
        for (const st of state.stems) {
          st.active = true;
          st.solo = false;
          st.gain = 1;
          st.filterHz = 16000;
          st.mode = "audio";
        }
        updateMasterReadouts();
        updateLiveNodes();
        renderStems();
        drawPianoRoll(state.playing ? currentLoopPhase() : -1);
        setStatus("Reset tempo, key, and stem levels to original studio mix.");
      });
    }

    if (els.midiResetBtn) {
      els.midiResetBtn.addEventListener("click", function () {
        if (!state.midiOrig) return;
        state.midiModel = JSON.parse(JSON.stringify(state.midiOrig));
        renderMidiTabs();
        drawPianoRoll(state.playing ? currentLoopPhase() : -1);
        setStatus("Restored original MIDI notes.");
      });
    }

    if (els.dlMidiBtn) {
      els.dlMidiBtn.addEventListener("click", function () {
        if (!state.midiModel || !state.kit) return;
        const midiBytes = encodeMidi(state.midiModel, state.targetBpm, state.transpose);
        const slug = safeSlug(state.kit.track.title);
        triggerDownload(new Blob([midiBytes], { type: "audio/midi" }), slug + "-" + state.targetBpm + "bpm.mid");
        setStatus("Downloaded edited Standard MIDI File (" + state.targetBpm + " BPM, " + transposeKeyLabel(state.kit.track.musicalKey, state.transpose) + ").");
      });
    }

    if (els.dlZipBtn) {
      els.dlZipBtn.addEventListener("click", async function () {
        if (!state.kit) return;
        setStatus("Packaging Remix Kit (.zip) with edited MIDI, stems, and Apollo recipe...");
        const slug = safeSlug(state.kit.track.title);
        const files = [];
        files.push({
          name: "apollo_remix_recipe.json",
          data: new TextEncoder().encode(JSON.stringify(buildRecipeObject(), null, 2))
        });
        if (state.midiModel) {
          files.push({
            name: slug + "-edited.mid",
            data: encodeMidi(state.midiModel, state.targetBpm, state.transpose)
          });
        }
        for (const st of state.stems) {
          if (st.rawBytes) {
            files.push({ name: "stems/" + slug + "-" + st.id + ".mp3", data: st.rawBytes });
          }
        }
        const zipBlob = buildZip(files);
        triggerDownload(zipBlob, slug + "-apollo-remix-kit.zip");
        setStatus("Downloaded " + slug + "-apollo-remix-kit.zip (" + files.length + " files) — drag straight into Apollo Desktop!");
      });
    }

    if (els.dlWavBtn) {
      els.dlWavBtn.addEventListener("click", async function () {
        if (!state.kit) return;
        setStatus("Rendering studio stereo WAV bounce of your custom mix...");
        try {
          const wav = await bounceCustomMixWav();
          const slug = safeSlug(state.kit.track.title);
          triggerDownload(wav, slug + "-custom-remix-" + state.targetBpm + "bpm.wav");
          setStatus("Bounced & downloaded " + slug + "-custom-remix-" + state.targetBpm + "bpm.wav.");
        } catch (err) {
          setStatus("WAV bounce failed: " + (err && err.message ? err.message : "Audio error"));
        }
      });
    }

    if (els.pubToggleBtn && els.pubForm) {
      els.pubToggleBtn.addEventListener("click", function () {
        els.pubForm.hidden = !els.pubForm.hidden;
        if (!els.pubForm.hidden && state.kit && els.pubTitle && !els.pubTitle.value) {
          els.pubTitle.value = state.kit.track.title + " (Remix)";
        }
      });
    }

    if (els.pubForm) {
      els.pubForm.addEventListener("submit", async function (ev) {
        ev.preventDefault();
        if (!state.kit) return;
        const title = String((els.pubTitle && els.pubTitle.value) || "").trim();
        if (title.length < 2) {
          if (els.pubStatus) els.pubStatus.textContent = "Enter a remix title (at least 2 characters).";
          return;
        }
        if (els.pubStatus) els.pubStatus.textContent = "Bouncing custom mix & publishing linked remix to Apollo Radio...";
        try {
          const wavBlob = await bounceCustomMixWav();
          const fd = new FormData();
          fd.append("title", title);
          fd.append("channelSlug", state.kit.track.channelSlug || "neo-soul");
          fd.append("bpm", String(state.targetBpm));
          fd.append("musicalKey", transposeKeyLabel(state.kit.track.musicalKey, state.transpose));
          fd.append("durationSec", String(Math.round(state.loopDurationBase * (state.baseBpm / state.targetBpm))));
          fd.append("parentTrackId", state.kit.track.id);
          fd.append("notes", String((els.pubNotes && els.pubNotes.value) || ("Remix of " + state.kit.track.title + " (" + state.targetBpm + " BPM, " + transposeKeyLabel(state.kit.track.musicalKey, state.transpose) + ")")).trim());
          fd.append("remixRecipe", JSON.stringify(buildRecipeObject()));
          fd.append("audio", new File([wavBlob], safeSlug(title) + ".wav", { type: "audio/wav" }));
          if (state.midiModel) {
            const mBytes = encodeMidi(state.midiModel, state.targetBpm, state.transpose);
            fd.append("midi", new File([mBytes], safeSlug(title) + ".mid", { type: "audio/midi" }));
          }

          const res = await fetch(RADIO_API + "/v1/tracks", { method: "POST", body: fd, credentials: "include" });
          const data = await res.json().catch(function () { return {}; });
          if (res.status === 401) {
            if (els.pubStatus) els.pubStatus.textContent = "Please sign in or create an account to publish your remix.";
            const activeAuth = window.LIKULABS_ACTIVE_AUTH;
            if (activeAuth && typeof activeAuth.openAuthModal === "function") {
              activeAuth.openAuthModal({
                title: "Sign in to publish your remix",
                subtitle: "Sign in or create a free LikuLabs account — your remix stays ready to publish.",
                onAuthenticated: function () {
                  if (els.pubStatus) els.pubStatus.textContent = "Signed in! Click Bounce & Publish Linked Remix to share your track.";
                }
              });
            }
            return;
          }
          if (!res.ok) {
            if (els.pubStatus) els.pubStatus.textContent = data.error || ("Publish failed (HTTP " + res.status + ").");
            return;
          }
          if (els.pubStatus) els.pubStatus.textContent = "Published! Your linked remix is now live on Apollo Radio Charts.";
          if (typeof state.onPublishedCallback === "function") state.onPublishedCallback();
          await openTrack(state.kit.track.id, state.onPublishedCallback);
        } catch (err) {
          if (els.pubStatus) els.pubStatus.textContent = "Remix publish failed: " + (err && err.message ? err.message : "Network error");
        }
      });
    }

    async function openTrack(trackId, onPublished) {
      stopPlayback();
      state.open = true;
      state.loading = true;
      state.onPublishedCallback = onPublished || null;
      modal.hidden = false;
      document.body.classList.add("wb-open");
      if (els.pubForm) els.pubForm.hidden = true;
      if (els.pubStatus) els.pubStatus.textContent = "";
      if (els.title) els.title.textContent = "Loading Remix Kit\u2026";
      if (els.sub) els.sub.textContent = "Loading studio stems & MIDI tracks\u2026";
      if (els.stemsHost) els.stemsHost.innerHTML = '<div class="wb-loading">Decoding studio stems &amp; MIDI tracks&hellip;</div>';
      setStatus("Loading Remix Kit\u2026");

      try {
        const res = await fetch(RADIO_API + "/v1/tracks/" + encodeURIComponent(trackId) + "/kit", { credentials: "include" });
        if (!res.ok) throw new Error("Kit HTTP " + res.status);
        const kit = await res.json();
        state.kit = kit;
        state.baseBpm = Number(kit.track.bpm || 90);
        state.targetBpm = state.baseBpm;
        state.transpose = 0;
        state.masterFilterHz = 18000;
        state.reverbWet = 0.14;

        if (els.title) els.title.textContent = kit.track.title;
        if (els.sub) {
          els.sub.textContent = "by " + kit.track.creatorName + " \u00B7 Ch. " + kit.track.channelNumber + " " + kit.track.channelName + " \u00B7 " + kit.track.bpm + " BPM \u00B7 " + kit.track.musicalKey;
        }
        if (els.parentBadge) {
          if (kit.track.parentTrack) {
            els.parentBadge.hidden = false;
            els.parentBadge.textContent = "Remix of " + kit.track.parentTrack.title + " by " + kit.track.parentTrack.creatorName;
          } else {
            els.parentBadge.hidden = true;
          }
        }
        if (els.bpmSlider) {
          els.bpmSlider.min = String(Math.max(48, Math.round(state.baseBpm * 0.65)));
          els.bpmSlider.max = String(Math.min(200, Math.round(state.baseBpm * 1.45)));
          els.bpmSlider.value = String(state.baseBpm);
        }
        if (els.pubTitle) els.pubTitle.value = kit.track.title + " (Remix)";

        // Render linked community remixes strip
        if (els.remixesList) {
          if (kit.remixes && kit.remixes.length) {
            els.remixesList.innerHTML =
              '<div class="wb-remixes-head">Community Remixes (' + kit.remixes.length + ")</div>" +
              '<div class="wb-remixes-row">' +
              kit.remixes.map(function (rm) {
                return '<button type="button" class="wb-remix-pill" data-open-remix="' + rm.id + '">' + rm.title + ' <span>by ' + rm.creatorName + ' &middot; ' + rm.bpm + ' BPM</span></button>';
              }).join("") +
              "</div>";
            els.remixesList.querySelectorAll("[data-open-remix]").forEach(function (b) {
              b.addEventListener("click", function () { openTrack(b.dataset.openRemix, onPublished); });
            });
          } else {
            els.remixesList.innerHTML = '<div class="wb-remixes-empty">Be the first to remix this track and publish your flip back to the community charts!</div>';
          }
        }

        const decodeCtx = ensureAudioCtx();
        const stemSources = (kit.stems && kit.stems.length)
          ? kit.stems
          : [{ id: "master", label: "Master Mix (" + kit.track.title + ")", color: "emerald", streamUrl: kit.track.streamUrl, peaks: null }];

        // Fetch MIDI + all stem MP3s in parallel
        const midiPromise = kit.midiUrl
          ? fetch(kit.midiUrl).then(function (r) { return r.ok ? r.arrayBuffer() : null; }).catch(function () { return null; })
          : Promise.resolve(null);

        const stemPromises = stemSources.map(async function (s) {
          const r = await fetch(s.streamUrl);
          const ab = r.ok ? await r.arrayBuffer() : null;
          const rawBytes = ab ? new Uint8Array(ab.slice(0)) : null;
          const buffer = (ab && decodeCtx) ? await decodeCtx.decodeAudioData(ab.slice(0)).catch(function () { return null; }) : null;
          return {
            id: s.id,
            label: s.label,
            color: s.color || "emerald",
            peaks: s.peaks || null,
            streamUrl: s.streamUrl,
            rawBytes,
            buffer,
            active: true,
            solo: false,
            gain: 1,
            filterHz: 16000,
            mode: "audio"
          };
        });

        const [midiAb, decodedStems] = await Promise.all([midiPromise, Promise.all(stemPromises)]);
        state.stems = decodedStems;
        state.loopDurationBase = (decodedStems[0] && decodedStems[0].buffer)
          ? decodedStems[0].buffer.duration
          : (4 * 4 * 60) / state.baseBpm;

        if (midiAb) {
          const parsed = parseMidi(new Uint8Array(midiAb));
          state.midiOrig = parsed ? JSON.parse(JSON.stringify(parsed)) : null;
          state.midiModel = parsed;
          if (parsed && parsed.tracks.length) {
            const pref = parsed.tracks.find(function (t) { return t.id === "keys"; }) || parsed.tracks[0];
            state.activeMidiTrackId = pref.id;
          }
        } else {
          state.midiOrig = null;
          state.midiModel = null;
        }

        if (els.dlMidiBtn) els.dlMidiBtn.hidden = !state.midiModel;

        state.loading = false;
        updateMasterReadouts();
        renderStems();
        renderMidiTabs();
        drawPianoRoll(-1);
        setStatus(
          decodedStems.length + " studio stem" + (decodedStems.length === 1 ? "" : "s") +
          (state.midiModel ? " + " + state.midiModel.tracks.length + "-track Standard MIDI loaded." : " loaded.") +
          " Click Play, solo lanes, tweak BPM/Key, or click notes in the Piano Roll."
        );
      } catch (err) {
        state.loading = false;
        setStatus("Could not load Remix Kit: " + (err && err.message ? err.message : "Network error"));
      }
    }

    return {
      openTrack,
      close: closeModal,
      parseMidi,
      encodeMidi,
      buildZip
    };
  }

  // Expose testable pure helpers + browser singleton
  window.APOLLO_REMIX_HELPERS = {
    parseMidi,
    encodeMidi,
    buildZip,
    transposeKeyLabel,
    midiNoteName
  };

  function boot() {
    window.APOLLO_REMIX_WORKBENCH = createWorkbench();
  }

  if (typeof document !== "undefined") {
    if (document.readyState === "loading") {
      document.addEventListener("DOMContentLoaded", boot);
    } else {
      boot();
    }
  }
})();
