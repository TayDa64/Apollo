# Ethiopian Genres Deep-Dive SOT Research & Overhaul Blueprint

> **Status**: Deep-Dive Research & Engineering Audit (Post `g_funk` P-Funk Commit `01a1482`)  
> **Scope**: Complete Source-of-Truth (SOT) musicological, harmonic, rhythmic, and acoustic overhaul of Apollo's three Ethiopian genres — **`ethio_jazz`**, **`ethiopian_traditional`**, and **`eskista`** — resolving why Ethiopian was the project's weakest-sounding genre despite ~230 KB of legacy code.

---

## 1. Forensic Audit: Five Root Causes of Apollo's Ethiopian Weakness

Auditing the live `ethio_jazz` render, [utils.py](file:///c:/dev/apollo/multimodal_gen/utils.py), [masenqo.py](file:///c:/dev/apollo/multimodal_gen/agents/performers/masenqo.py), [assets_gen.py](file:///c:/dev/apollo/multimodal_gen/assets_gen.py), and [audio_renderer.py](file:///c:/dev/apollo/multimodal_gen/audio_renderer.py) uncovered **five concrete, verifiable bugs**:

### Bug 1 — Wrong *Qenet* Intervals in BOTH `utils.ScaleType` AND `QenetTheory`
Ethiopian music's entire emotional and recognizable identity comes from its four **dihemitonic/anhemitonic 5-note *qenet* (*kiñit*)** modal systems (Ashenafi Kebede; Kay Kaufman Shelemay; Yared School of Music; EMIR dataset). Auditing the codebase revealed that **5 of 6 Ethiopian scales in `utils.py` and 3 of 6 in `masenqo.py` were musicologically wrong**:

| Qenet Mode | True Ethnomusicological SOT (Semitones from Root) | Notes in Key of A | Legacy `utils.ScaleType` (BROKEN) | Legacy `masenqo.py` `QenetTheory` |
|---|---|---|---|---|
| **Tizita Major** | `[0, 2, 4, 7, 9]` (`2–2–3–2–3`) | `A, B, C#, E, F#` | `[0, 2, 5, 7, 9]` ❌ (missing 3rd!) | `[0, 2, 4, 7, 9]` ✅ |
| **Tizita Minor** | **`[0, 2, 3, 7, 8]`** (`2–1–4–1–4`) | **`A, B, C, E, F`** | Aliased to `PENTATONIC_MINOR` `[0, 3, 5, 7, 10]` ❌ (Western blues!) | `[0, 2, 3, 7, 8]` ✅ |
| **Bati Major** | **`[0, 4, 5, 7, 11]`** (`4–1–2–4–1`) | **`A, C#, D, E, G#`** | Aliased to `PENTATONIC_MAJOR` `[0, 2, 4, 7, 9]` ❌ | `[0, 2, 4, 6, 7]` ❌ |
| **Bati Minor** | **`[0, 3, 5, 7, 10]`** (`3–2–2–3–2`) | **`A, C, D, E, G`** | `[0, 3, 5, 7, 10]` ✅ | `[0, 2, 3, 6, 7]` ❌ |
| **Ambassel** | **`[0, 1, 5, 7, 8]`** (`1–4–2–1–4`) | **`A, Bb, D, E, F`** | `[0, 2, 5, 7, 10]` ❌ | `[0, 1, 5, 7, 8]` ✅ |
| **Anchihoye** | **`[0, 1, 5, 6, 9]`** (`1–4–1–3–3`) | **`A, Bb, D, Eb, F#`** | Aliased to **7-note Western `MAJOR`** `[0, 2, 4, 5, 7, 9, 11]` ❌❌ | 7-note harmonic minor `[0, 2, 3, 5, 7, 8, 11]` ❌ |

Because `TIZITA_MINOR` in `utils.py` was aliased to Western blues minor pentatonic `[0, 3, 5, 7, 10]`, every single `ethio_jazz` melody generated via `utils.ScaleType.TIZITA_MINOR` **completely lacked the signature Ethiopian minor-2nd interval leaps (`B–C` and `E–F` in A Tizita minor)** that instantly signal Ethiopian music to human ears!

### Bug 2 — Out-of-Qenet Harmonic Clashes ("Disorganized")
- In the live Gemma 4 `ethio_jazz` run, the LLM emitted `Am → D#dim → G → C`.
- Against A Tizita Minor (`A, B, C, E, F`), `D#dim` (`D#, F#, A`) and `G` (`G, B, D`) introduce constant **minor-2nd dissonances** (`D#` vs `E`, `F#` vs `F`, `G` vs `F`), AND `krar` plucked `D#dim` notes that cannot exist on a 5-string *qenet*-tuned bowl lyre.
- **SOT Reality (Mulatu Astatke — *"Five Against Twelve"*)**: Classic Ethio-Jazz (*Yègellé Tezeta*, *Tezeta*, *Yekermo Sew*, *Gubèlyé*) uses **spacious, hypnotic, minimal-movement modal vamps** whose chords are **strictly consonant with the active 5-note *qenet***:
  - **A Tizita Minor** (`A, B, C, E, F`): `Am`, `Am(add9)`, `Fmaj7` (`F, A, C, E` — **all 4 notes inside Tizita Minor!**), `E(no3)` / `Esus4` / `E7b9` (`E, G#, B, D, F` at turnaround only), `Dm(add9)/A` pedal! Notice `Fmaj7 ↔ Am` shares **3 common tones (`A, C, E`)** and moves one note (`F ↔ E`) — that haunting `i ↔ bVImaj7` oscillation IS the signature sound of *Yekermo Sew* (`Gm ↔ Eb`) and *Tezeta*!
  - **A Ambassel** (`A, Bb, D, E, F`): `Dm`, `Bbmaj7` (`Bb, D, F, A` — all 4 notes inside Ambassel!), `A5`/`Asus4`, `Em(b5)` modal drone!
  - **A Bati Minor** (`A, C, D, E, G`): `Am7` (`A, C, E, G` — all 4 notes inside Bati Minor!), `Dm7`, `Em7`, `G6/9`!
  - **A Anchihoye** (`A, Bb, D, Eb, F#`): Modal drone on `A` / `D` with tense `Bbmaj7` / `Eb` / `D7b9` colors — never generic Western `I–IV–V–I` triads!

### Bug 3 — Choppy, Hard-Truncated Procedural Plucks ("Multiple Plucked Sounds with Short Decay")
- Measuring `generate_krar_tone()` in [assets_gen.py](file:///c:/dev/apollo/multimodal_gen/assets_gen.py#L2412) revealed:
  - When a MIDI note has duration `0.45–0.55 beats` (`~260 ms` at 104 BPM), `generate_krar_tone()` **hard-truncates the Karplus-Strong delay line at `duration`** (`num_samples = int(duration * sample_rate)`), chopping off the natural acoustic string decay!
  - On top of that, `audio_renderer.py` forced `krar_profile = 'azmari_bright'` (`centroid = 1718 Hz`) in `ethio_jazz`, and our previous arrangement piled `krar` (107 choppy plucks) + `upright_bass` (plucked pizzicato) + `rhodes` (struck tine) + `kebero` (102 hits) + `jazz_kit` (205 hits) simultaneously!
- **Acoustic SOT Reality**:
  - A real acoustic **krar** uses gut/nylon open strings over a goatskin-covered wooden bowl. When plucked open, each string **rings naturally for `1.0–1.8 seconds`** (overlapping sympathetically with the next pluck — like a harp or nylon guitar with sustain!). Short muted decay (`~200 ms`) happens ONLY on intentional palm-damped *tefaq* rhythmic accents.
  - Furthermore, **classic Mulatu Astatke Ethio-Jazz rarely uses krar at all** — its iconic harmonic/textural core is **warm sustained Hammond/Farfisa organ + glassy vibraphone (`GM prog 11`) + Rhodes + hypnotic electric/upright bass + Afro-Latin congas (`GM 62–64`) / subtle brushed kit + smoky tenor sax / trumpet / flute unison phrases**! When `krar` *is* requested in `ethio_jazz`, it must play a **spacious, warm, naturally ringing (`>= 1.1s` tail) 5-string *qenet* ostinato** (never short 250 ms bright staccato blips!).

### Bug 4 — Orphaned 230 KB Ethiopian Performer Code & Missing Real Samples
- `multimodal_gen/ethiopian_samples.py` looks for real MP3s in `assets/references/ethiopian/source_mp3/`, which does not exist on disk.
- Meanwhile `FluidR3_GM.sf2` (already provisioned!) contains high-quality **real acoustic recordings** for:
  - **Hammond / Drawbar Organ (`GM 16`)**, **Vibraphone (`GM 11`)**, **Fender Rhodes (`GM 4`)**
  - **Nylon Acoustic Guitar (`GM 24`) & Orchestral Harp (`GM 46`)** (which, when layered gently with warm body-filtered krar resonance or used cleanly on `krar`, have genuine natural acoustic pluck-and-ring decay instead of raw buzzing Karplus-Strong!)
  - **Tenor Sax (`GM 66`)**, **Muted Trumpet (`GM 59`)**, **Flute (`GM 73`)**
  - **Acoustic Bass (`GM 32`) / Electric Finger Bass (`GM 33`)**
  - **GM Congas/Bongos (`ch 9` notes `60–64`)** alongside warm low-passed `kebero` body resonance!

### Bug 5 — Conflating Three Distinct Ethiopian Genres
| Dimension | **`ethio_jazz`** ("Swinging Addis") | **`ethiopian_traditional`** (*Azmari Bet / Zema*) | **`eskista`** (Highland Dance) |
|---|---|---|---|
| **Reference Masters** | Mulatu Astatke (*Éthiopiques Vol. 4*), Hailu Mergia, Getatchew Mekurya | Asnakech Worku, Bahru Kegne, Alemu Aga (*Begena*) | Habtamu Tadla, Tilahun Gessesse, Gondar/Wollo/Gojjam ensembles |
| **Meter & Tempo** | `4/4` Afro-Latin *guajira/cha-cha* or `12/8` *chik-chika* sway (`88–114 BPM`) | `6/8` slow sway or free rubato ballad (`72–98 BPM`) | Driving `6/8` or `12/8` (`3+3` additive shoulder pulse, `110–128 BPM`) |
| **Primary Qenet** | *Tizita Minor* (`0,2,3,7,8`), *Ambassel* (`0,1,5,7,8`), *Anchihoye* (`0,1,5,6,9`) | *Tizita Major/Minor*, *Ambassel*, *Anchihoye* | *Bati Major* (`0,4,5,7,11`), *Bati Minor* (`0,3,5,7,10`), *Tizita Major* |
| **Harmony** | **Minimal hypnotic modal vamp**: `i ↔ bVImaj7` (`Am ↔ Fmaj7`, `Gm ↔ Eb`), occasional `V7sus4` turnaround — **strictly qenet-consonant!** | **Zero Western triadic progressions!** Open 5-string *qenet* drone/ostinato + **heterophony** (melody & krar share the exact 5 pitches) | Cyclical 2-bar pentatonic riff / drone (`i ↔ IV` or pedal tonic) |
| **Core Ensemble** | Organ / Vibraphone / Rhodes + warm hypnotic bass ostinato + soft brushed kit & congas/kebero + **spacious singing tenor sax / trumpet / flute** | **No Western drum kit!** Warm ringing *krar* (or buzzing *begena*) + singing *masenqo* / *washint* + organic hand *kebero* | Driving *kebero* (bass + slap + *atamo* calls) + rhythmic *tefaq* *krar* + energetic *washint* / *masenqo* bursts |
| **Arrangement Space** | **Hypnotic & spacious**: bass + organ/vibes hold a steady trance groove; horns enter for 2–4 bar haunted phrases with 35–45% silence! | **Intimate & conversational**: solo instrument responds to open ringing krar arpeggios | **High-energy call-and-response**: dense rhythmic interlock during chorus, percussion breaks on bar 4/8 |

---

## 2. Overhaul Architecture (Modular, Zero-Regression, Ready to Build)

### Module 1 — Authoritative Ethiopian Musicology Engine (`multimodal_gen/ethiopian_sot.py`)
A single pure-Python Source-of-Truth module for all Ethiopian genres (without breaking legacy `utils.ScaleType` enum aliases that existing tests may inspect!):
1. **Exact SOT Qenet Tables (`QENET_INTERVALS`)**:
   - `tizita_major`: `(0, 2, 4, 7, 9)`
   - `tizita_minor`: `(0, 2, 3, 7, 8)`
   - `bati_major`: `(0, 4, 5, 7, 11)`
   - `bati_minor`: `(0, 3, 5, 7, 10)`
   - `ambassel`: `(0, 1, 5, 7, 8)`
   - `anchihoye`: `(0, 1, 5, 6, 9)`
2. **Qenet-Safe Harmonic Sanitizer (`sanitize_ethiopian_chord_map`)**:
   - Audits any LLM-generated `chord_map` (such as Gemma 4's `Am → D#dim → G → C`) against the active *qenet* pitch-class set!
   - Counts out-of-qenet minor-2nd clashes; replaces clashing chords (`D#dim`!) with **authentic Mulatu modal equivalents** (e.g., `Am` → `Fmaj7` → `Am(add9)` → `E7sus4` for A Tizita Minor, `Dm` → `Bbmaj7` → `Dm` → `Asus4` for D Ambassel, `Am7` → `Dm7` → `Am7` → `Em7` for A Bati Minor)!
   - Enforces **minimal modal movement** (2-bar holds or slow `i ↔ bVImaj7` vamps in Verse, subtle `iv / V7sus4` lift in Chorus) so `ethio_jazz` immediately feels **hypnotic, grounded, and organized** rather than chaotic!
3. **Authentic Ethiopian Phrase & Arrangement Generators**:
   - **`ethio_jazz` Ensemble**:
     - **Hypnotic Bass Ostinato**: Iconic Mulatu 2-bar repeating melodic bass riff (*Yekermo Sew* / *Yègellé Tezeta* style — e.g., root → 5th → b6 → 5th → root with *chik-chika* lilt) instead of generic walking bebop quarter notes!
     - **Spacious Organ / Rhodes / Vibraphone Bed**: Sustained warm 2-bar modal pads/chords (`CC64` pedaled, soft attack, **not** choppy staccato plucks!) that let the bass and horns breathe.
     - **Singing Unison/Solo Horn Lines (`tenor_sax`, `trumpet`, `flute`)**: Built strictly from the true 5-note *Tizita Minor* (`[0, 2, 3, 7, 8]`) / *Ambassel* (`[0, 1, 5, 7, 8]`) scale with **authentic *qenet* melodic contours** (characteristic wide minor-3rd/major-3rd leaps followed by lingering half-step resolutions `F→E` and `C→B→A`, long sustained singing notes `1.5–2.5 beats` with `CC11` breath swells + delayed `CC1` vibrato, and generous 1–2 bar breathing rests!).
     - **Warm Ringing Krar (when present)**: Strictly restricted to the **5 open *qenet* strings**, sparse gentle arpeggiated pulses (`2–3` notes/bar with **long overlapping sustain `1.5–2.0 beats`** — NEVER choppy 250 ms staccato!).
     - **Clean Ethio-Jazz Rhythm Section**: Warm brushed/soft jazz kit (`kick` + gentle `snare` cross-stick/brush + soft `ride`) + warm low-passed **conga/kebero** Afro-Latin *chik-chika* groove (`1` unified pulse, zero clutter!).
   - **`ethiopian_traditional` Ensemble**:
     - Zero Western drum kit (organic `kebero` only), warm ringing 5-string *qenet* `krar` arpeggios (or meditative `begena` drone), singing heterophonic `masenqo`/`washint` melody in strict *Tizita*/*Ambassel*!
   - **`eskista` Ensemble**:
     - True `6/8` compound meter (`3+3` additive groove), crisp *kebero* bass+slap dance drive, rhythmic *tefaq* `krar` pattern, energetic *Bati*/*Tizita* `washint`/`masenqo` call-and-response!

### Module 2 — Warm Natural Ringing Krar & Kebero Timbre Upgrade
- **Fix the root cause of "harsh short-decay plucks"**:
  - In `patch_voice_synth.py`, add dedicated **`synthesize_warm_krar_tone()`** (using warm nylon/gut bowl-lyre modeling with **minimum natural ring decay `>= 1.15s` regardless of short MIDI note-off**, warm 350/650 Hz wooden-bowl body resonance, smooth 2.4 kHz low-pass damping — zero harsh `azmari_bright` metallic buzz!) AND route `krar` in `hybrid_stem_renderer.py` through **`patch_voice`** (`krar_warm` or gentle hybrid blend with FluidSynth Nylon Guitar `GM 24` when SF2 is available!).
  - Route `ethio_jazz` `kebero` through warm, woody goatskin body-tuned synthesis (`90 Hz` deep doom + warm `380 Hz` dry hand slap, gentle low-pass `< 2.8 kHz`, zero harsh click) OR clean FluidSynth GM Congas (`ch 9` notes `62–64`) layered with warm sub-body!
  - Zero edits to protected monoliths (`assets_gen.py`, `audio_renderer.py`, `midi_generator.py`, `main.py`, `MainComponent.cpp`) required!

### Module 3 — Dedicated Ethiopian SOT Verification Suite (`tests/test_ethiopian_sot_overhaul.py`)
1. **Strict Qenet Pitch Purity**: Asserts 100% of melody & krar notes in `ethio_jazz` (*Tizita Minor* `[0,2,3,7,8]`), `ethiopian_traditional` (*Ambassel* `[0,1,5,7,8]`), and `eskista` (*Bati* `[0,3,5,7,10]` / `[0,4,5,7,11]`) belong to the exact SOT 5-note *qenet* (zero Western blues `[0,3,5,7,10]` leakage in *Tizita Minor*!).
2. **Zero Qenet-vs-Chord Minor-2nd Clashes**: Feeds Gemma 4's real `Am → D#dim → G → C` plan through `sanitize_ethiopian_chord_map()` and verifies `D#dim` is cleanly re-harmonized to qenet-consonant modal harmony (`Am ↔ Fmaj7 ↔ E7sus4`).
3. **Natural Acoustic Ring & Anti-Choppy Gate**: Verifies `krar` notes ring naturally (`>= 0.85s` sustain/decay) with warm centroid (`< 1600 Hz`) and `ethio_jazz` renders with `centroid 900–1700 Hz`, `flatness < 0.02`, `harmonic_ratio >= 0.55`, and `OutputAnalyzer.passed == True` across all 3 Ethiopian sub-genres (`ethio_jazz`, `ethiopian_traditional`, `eskista`)!
4. **Live Gemma 4 Re-Render**: Re-run `ethio_jazz` live through `scripts/apollo_local_gguf_smoke.py` for direct A/B listening!
