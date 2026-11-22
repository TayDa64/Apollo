# Apollo Genre SOT Authenticity & Instrument-Agnostic Composition Research

> **Status**: Research & Architecture Specification (Pre-Implementation, Post Phase A/B Commit `8299902`)  
> **Scope**: All **17 canonical Apollo genres** (`g_funk`, `boom_bap`, `ethio_jazz`, `trap_soul`, `house`, `trap`, `drill`, `lofi`, `rnb`, `neo_soul`, `jazz`, `rock`, `pop`, `ambient`, `cinematic`, `ethiopian_traditional`, `eskista`), with deep musicological grounding, root-cause audio/MIDI diagnostics, and an **instrument-agnostic genre translation architecture** so a genre remains unmistakably authentic even when played by non-traditional instruments.

---

## 1. Empirical Listening & MIDI Diagnosis (Why Phase A/B Still Sounded Mechanical)

Phase A/B fixed timbre harshness, eliminated the 115-second dither-silence tail, provisioned `FluidR3_GM.sf2`, and passed `OutputAnalyzer` spectral/drum targets (`5/5` live Gemma 4 renders). However, human listening to `output/apollo_gguf_benchmark/g_funk/apollo_smoke.wav` and `ethio_jazz/apollo_smoke.wav` exposed **four structural musical flaws**, each empirically confirmed by inspecting the generated MIDI files:

### 1.1 Split Groove-Clock Bug ("Trippy Off-Beat / Out-of-Sync Drums")
Direct tick inspection of `output/apollo_gguf_benchmark/g_funk/apollo_smoke.mid` (`92 BPM`, `480 PPQ`) revealed a **52 ms rhythmic collision** between drums and melodic tracks:

| Track | Measured Bar-1 Beat Onsets (`beats`) | Active Swing Grid | Error vs. Drums |
|---|---|---|---|
| `Drums: drum` (`GFunkStrategy`) | `0.000, 0.535, 1.002, 1.538, 2.002, 2.535, 3.004, 3.533` | **8th-note swing** (`+0.035–0.038` beats ≈ `+23–25 ms` on every `&` beat) | Reference |
| `Bass: bass` (`score_plan_binder`) | `0.000, 0.771, 1.500, 2.271, 3.000, 3.500` | **16th-note swing** only (`0.75→0.771`, `2.25→2.271`; **`1.5` & `3.5` dead straight!**) | **−25 ms clash on beats 2& and 4&** |
| `Keys: rhodes` (`score_plan_binder`) | `0.000, 2.500` (with 8-tick strum) | Straight on 8ths | **−23 ms clash on beat 3&** |
| `Lead: whistle` (`score_plan_binder`) | `0.000, 1.271, 2.271, 3.271` | 16th-note swing (`1.25→1.271`) | Uncorrelated with drum 8th bounce |

Similarly, in `ethio_jazz/apollo_smoke.mid`:
- Two separate percussion tracks (`Drums: kebero` + `Percussion: kebero`) emitted conflicting accent grids (`[0.0, 1.0, 2.0, 2.5, 3.0]` vs. `[0.0, 2.5, 3.0, 1.5, 2.0]`), while `Keys: rhodes` played straight 8ths (`0.0, 1.5, 2.5, 3.0`) and `Lead: tenor_sax` swung odd 16ths (`1.767, 2.767`).

**Musicological SOT Confirmation**: Empirical groove studies (Kilchenmann & Senn, 2015; Datseris et al., 2019; Madison et al.; Keil's *Participatory Discrepancies*) show that listeners experience maximum groove when all ensemble members share **one coherent macro-subdivision clock** and inter-instrument microtiming deviations remain within a tight **Goldilocks pocket** (`~5–22 ms`). Once offsets cross `~30–40 ms` or instruments disagree on *which* subdivision is swung (`8th` vs. `16th`), perceived groove collapses into "sloppy / trippy / out-of-sync."

### 1.2 Mechanical Strings & Static Timbral Expression
- `score_plan_binder.py` emitted raw `note_on`/`note_off` blocks with zero MIDI expression controllers (`CC1` modulation/timbre crossfade, `CC11` bow/breath volume contour, `CC64` sustain pedal lifts on chord changes, `CC74` brightness arc, pitch-bend micro-slides).
- Bowed and plucked strings (`violin`, `cello`, `strings`, `krar`, `masenqo`, `guitar`) require **articulation physics** (bow-change micro-gaps, delayed vibrato ramp on sustained notes, realistic 25–60 ms chord strums, muted/choked offbeat plucks) — without them, even a real SoundFont sounds robotic.
- Note: `multimodal_gen/dynamics.py` already provides `generate_phrase_cc_events()`, and `multimodal_gen/performance_models.py` already models limb/player touch, but neither was wired into the ScorePlan pipeline.

### 1.3 1-Bar Loop Repetition Instead of Musical Score Architecture
- In `score_plan_binder.py`, bass, chord, and krar generators repeated identical 1-bar rhythmic templates for 20–32 bars straight, while leads used memoryless `rng.choice([-2, -1, 1, 2])` pitch steps on fixed slots.
- Authentic scores develop **4-bar and 8-bar phrase forms** (`A – A' – B – A'` / antecedent–consequent pairs), deliberate **negative space** (rests/breaths), bar-4/8 rhythmic & melodic turnarounds, and section contrast (intro sparsity → verse pocket → pre-chorus climb → chorus peak → bridge harmonic shift).
- Note: `multimodal_gen/motif_engine.py` (`MotifGenerator`) and `multimodal_gen/section_variation.py` (`SectionVariationEngine`) already exist in the codebase but were bypassed.

### 1.4 Under-Developed Diatonic & Functional Chord Movement
- When Gemma 4 omitted `chord_map` (which happened on `boom_bap`, `trap_soul`, and `house` in local grammar-constrained runs) or emitted a repetitive 4-bar triad loop, `score_plan_binder.py` held a single static tonic chord (`Dm`, `Fm`, `Cm`) for the entire piece.
- Real compositions rely on **functional harmonic syntax** (`Tonic → Predominant → Dominant → Resolution`), **secondary dominants** (`V7/ii`, `V7/vi`, `V7/V`), **tritone substitutions** (`bII7`), **modal interchange / borrowed chords** (`bVImaj7`, `bVII7`, `iv7`), **extended voicings** (`m9`, `maj9`, `13sus4`, `7#9`, `m11`), **bar-4/8 turnarounds**, and **Ethiopian "five against twelve" modal floating** (Mulatu Astatke).
- Note: `multimodal_gen/intelligence/harmonic_brain.py` (`HarmonicBrain` + `assets/voicing_corpus.json`) already implements voice-leading rules and corpus voicings, but lacks full 17-genre functional progression grammars, secondary-dominant/substitution passes, and section-level harmonic contrast.

---

## 2. Core Architectural Insight: Decoupling Genre Identity from Instrument Choice

Most music generators hard-couple genre to timbre (`G-Funk = whine lead + talkbox`, `Ethio-Jazz = krar + kebero`, `Rock = distorted guitar`). When a user asks for an **atypical pairing** — e.g.:
- *"G-Funk beat played with acoustic cello, nylon guitar, and flute"*
- *"Boom Bap played with string quartet and harp"*
- *"Ethio-Jazz played with synth bass, electric piano, and electric guitar"*
- *"Deep House played with acoustic upright bass, marimba, and violin"*

timbre-coupled engines fail immediately. Grounded in computational musicology (formal grammars, FIGARO / NotaGen disentangled style conditioning, Mulatu Astatke's cross-cultural orchestration), **authentic genre identity is encoded across five instrument-agnostic layers**:

```mermaid
flowchart TD
    G["Target Genre SOT Profile (1 of 17)"] --> L1["Layer 1: Unified Master Groove Clock\n(Meter, Swing Grid 8th/16th/12-8, Role Pocket ms <= 22ms)"]
    G --> L2["Layer 2: Functional Diatonic & Modal Harmony\n(T-PD-D-T, Sec. Dominants, Modal Interchange, Qenet, Section Shifts)"]
    G --> L3["Layer 3: Multi-Bar Phrase & Motif Score Engine\n(4/8-bar A-A'-B-A' Forms, Antecedent/Consequent, Turnarounds, Rests)"]
    L1 --> L4["Layer 4: Instrument-Agnostic Articulation Translator\n(Genre Role Idiom × Physical Instrument Capabilities)"]
    L2 --> L4
    L3 --> L4
    I["Chosen Instruments (Typical OR Atypical)"] --> L4
    L4 --> L5["Layer 5: Expressive MIDI CC + Genre Mix/Space Fingerprint\n(CC1/CC11/CC64/CC74, Pitch Bend, Era Space & Dynamics)"]
```

### The Five Decoupled Layers

1. **Layer 1 — Unified Master Groove Clock (`MasterGrooveClock`)**:
   - Every track in the piece queries **one single timing function**: `clock.resolve_tick(bar, beat_float, role, limb) -> int`.
   - Explicitly declares `subdivision_grid` (`straight_16`, `swing_8`, `swing_16`, `compound_6_8`, `compound_12_8`, `rubato_free`) and exact `swing_ratio` (e.g., `0.50` straight, `0.57` MPC Boom Bap 16th swing, `0.60` G-Funk 8th bounce, `0.66` Jazz/Ethio-Jazz triplet swing).
   - Applies bounded **role pocket offsets** in milliseconds (converted via BPM to ticks and clamped to `[-12 ms, +22 ms]`) — e.g., Boom Bap snare `+14 ms`, G-Funk lead `+12 ms`, House kick `0 ms`, Rock snare `-4 ms` push — so instruments feel *humanly locked* rather than phase-clashing.
   - Replaces ad-hoc strategy swing vs. binder swing: drum strategies output **unswung canonical grid positions** (or declare their grid), and `MasterGrooveClock` applies swing + humanization uniformly across drums, bass, harmony, and leads.

2. **Layer 2 — Diatonic Functional & Modal Harmony Engine (`GenreHarmonyEngine`)**:
   - Upgrades `HarmonicBrain` with a two-stage pipeline:
     1. **Macro Harmonic Planner**: Generates section-differentiated 4-bar / 8-bar progressions (when `chord_map` is absent or overly static) using genre-specific **functional grammar + probabilistic transitions**:
        - **Diatonic backbone**: Tonic (`I/i`, `vi/III`), Predominant (`ii/iiø`, `IV/iv`), Dominant (`V7`, `vii°`).
        - **Chromatic enrichment** (genre-weighted probability): Secondary dominants (`V7/ii`, `V7/V`, `V7/vi`), tritone substitutions (`bII7 → I`), passing diminished (`#i°7`, `#iv°7`), modal interchange (`bVImaj7`, `bVII7`, `iv7` in major; Dorian `IV7` in minor), and bar-4/8 **turnarounds** (`ii–V–I`, `i–VI–iiø–V7`, backdoor `bVII7 → I`).
        - **Ethiopian "Five Against Twelve" Modal Harmony**: Locks melody strictly to the 5-note *qenet* (`Tizita`, `Bati`, `Ambassel`, `Anchihoye`) while floating rich modal/jazz chord colors underneath (minor 6/9, sus4, pedal-bass modal shifts, b2/b5 tension in *Anchihoye*).
        - **Section harmonic contrast**: Intro (tonic pedal or 2-chord vamp) → Verse (core progression) → Pre-Chorus (predominant/dominant tension build) → Chorus (full functional lift + climax voicing) → Bridge (relative major/minor or subdominant departure + dominant turnaround back).
     2. **Smooth Voice-Leading Realizer**: Minimizes total semitone motion across inner voices (`HarmonicBrain.voice_lead_progression`), preserves common tones, avoids muddy close-position intervals below C3 (`MIDI 48`), and outputs genre-idiomatic voicing spreads (`drop-2`, `rootless shell`, `quartal`, `power-5th`, `open orchestral SATB`, `parallel planing`).

3. **Layer 3 — Multi-Bar Score & Motif Architecture (`PhraseScorePlanner`)**:
   - Composes **4-bar and 8-bar musical sentences** rather than 1-bar loops:
     - **Macro Phrase Form**: `A` (bars 1–2, statement) → `A'` (bars 3–4, rhythmic/cadential variation ending on tension/half-cadence) → `B` (bars 5–6, melodic contour contrast / register lift) → `A''` (bars 7–8, resolution + turnaround into next section).
     - **Deliberate Rests & Breathing**: Every melodic phrase enforces a `20–40%` rest budget (genre-dependent: sparse negative space in `trap_soul`/`ambient`, conversational call-and-response in `g_funk`/`ethio_jazz`, driving rhythmic hooks in `house`/`eskista`).
     - **Rhythmic & Bass Variation**: Bass and harmony vary across a 4-bar cycle (bar 1 anchor, bar 2 syncopated answer, bar 3 anticipation/extension, bar 4 fill/walk-up turnaround into bar 5).
     - **Drum Arrangement Evolution**: 4-bar drum phrases with subtle hi-hat/ghost-snare micro-variations on bars 2 & 4, open-hat lift on bar 4&, and section-boundary fills/builds/drops.

4. **Layer 4 — Instrument-Agnostic Role × Articulation Translator (`ArticulationTranslator`)**:
   - Every instrument (whether `FluidR3_GM.sf2` program, `InstrumentPatchV1`, or Ethiopian instrument) has a **Physical Instrument Profile**:
     - `envelope_class`: `bowed_string` (violin, viola, cello, contrabass, masenqo, strings), `plucked_string` (acoustic/electric guitar, krar, begena, harp, bass guitar, upright pizz), `struck_keys` (piano, rhodes, wurlitzer, clavinet, marimba, vibes), `sustained_keys` (organ, pad, choir), `wind_reed` (sax, trumpet, trombone, flute, washint, clarinet, oboe), `analog_synth` (talkbox, whine lead, moog bass, 808, synth lead).
     - Physical bounds: `comfortable_midi_range`, `max_polyphony`, `supports_sustain`, `supports_bend`, `default_strum_ms`, `attack_latency_ms`.
   - Every genre defines **Role Articulation Directives** (independent of instrument):
     - `gate_style` (`choked_chop`, `staccato_funk`, `legato_glide`, `sustained_wash`, `bounced_swing`, `syncopated_stab`).
     - `ornament_style` (`qenet_grace_turn`, `blues_chromatic_slide`, `jazz_enclosure`, `classical_appoggiatura`, `none`).
     - `velocity_contour` (`phrase_arch`, `downbeat_heavy`, `backbeat_accent`, `ghost_pocket`, `flat_club`).
   - **Translation Rules for Atypical Pairings**:
     - *Bowed string playing a rhythmic/funk/hip-hop role* (e.g., cello on G-Funk bass or violin on Boom Bap chords): switches from slow sustained legato to short-gate **spiccato / pizzicato / detache** (`gate=0.45–0.60`), crisp bow accents on swung offbeats, pitch-slide approaches into bar-4 turnarounds, and `CC11` bow-weight pulses — never flat robotic organ-like blocks.
     - *Plucked string playing a sustained/pad/soul role* (e.g., harp or guitar in Trap Soul / Neo-Soul): translates sustained chords into **rolled arpeggiated strums** (`35–65 ms` roll across chord tones) with `CC64` sympathetic sustain and delicate re-plucking on harmonic changes.
     - *Keys/Piano playing an Ethio-Jazz krar or G-Funk lead role*: restricts melodic pitches to the 5-note *qenet* with grace-note mordents (`30 ms` crushed acciaccatura below target pitch) or bluesy chromatic grace approaches, using `CC64` syncopated pedal damping to emulate *krar* *tefaq* mutes.
     - *Synth playing a Jazz / Ethio-Jazz / Acoustic role*: shapes velocity-to-filter cutoff (`CC74`), adds subtle breath-like `CC11` swells, enforces natural rest phrasing (no infinite sustain), and runs through room/spring spatial cohesion.
     - *Wind/Brass playing a House / G-Funk chord stab role*: splits 4-note voicings into tight synchronized horn stabs (`gate=0.35–0.50`) with brass swell-bite (`CC11` quick ramp `75→115`).

5. **Layer 5 — Expressive MIDI CC & Genre Sonic Fingerprint**:
   - **MIDI Expression Injection** (applied cleanly to FluidSynth GM tracks AND read by `patch_voice_synth.py`):
     - `CC11` (Expression): Smooth per-phrase arch swells (`72→112→84`) on strings, brass, sax, pads, and leads; bow-change micro-dips (`-18`) between long legato string notes.
     - `CC1` (Modulation): Delayed vibrato ramp (`0 → 35–65`) entering `180 ms` after attack on sustained notes (`>= 1 beat`) for strings, sax, flute, talkbox, and whine lead.
     - `CC64` (Sustain Pedal): Automatic pianist half-pedaling (`127` held across chord, brief `0` lift `20 ticks` before each new chord change) on piano/Rhodes/harp so chords bloom without muddying changes.
     - `Pitch Bend`: Short idiomatic slides (`-2` semitones → `0` over `50–80 ms`) for G-Funk leads, blues/soul licks, *masenqo*/*washint* bends, and UK Drill 808 glides.
   - **Genre Sonic/Mix Fingerprint** (instrument-agnostic acoustic space & dynamics in `hybrid_stem_renderer.py`):
     - Convolution/algorithmic **genre space** (short warm room for `boom_bap`/`g_funk`, vintage spring/room reverb for `ethio_jazz`/`jazz`, wide atmospheric hall for `trap_soul`/`cinematic`/`ambient`, tight punchy club space + subtle kick-triggered sidechain ducking on harmony/pads for `house`).
     - Era bandwidth & glue (e.g., gentle warm tape saturation + `6.5 kHz` sampler softness on `boom_bap`/`lofi`, clean deep sub headroom on `trap`/`drill`/`trap_soul`).

---

## 3. Complete 17-Genre Source-of-Truth (SOT) Specification Matrix

### Tier 1 — Core 5 Target Genres (Deep Dive)

| Genre | Tempo & Meter | Master Groove Clock (`grid` / `swing_ratio` / role pocket ms) | Scale & Functional Harmony SOT | Phrase & Score Architecture | Articulation & Production Fingerprint |
|---|---|---|---|---|---|
| **`g_funk`** | `85–98 BPM`, `4/4` | `swing_8` (`0.58–0.61` laid-back bounce); Kick `0 ms`, Snare `+10 ms`, Bass `+6 ms`, Lead `+12 ms` | Minor / Dorian vamp (`i7 – iv7 – v7`, `i7 – IV7` Dorian lift, bar-8 `V7#9` or chromatic `bII7` turnaround); P-Funk blues chromatic approaches | 4-bar call-and-response between bass bounce, Rhodes backbeat comp, and alternating lead phrases (talkbox call bars 1–2, whine response bars 3–4); chorus adds harmony lift | Legato portamento glide + delayed vibrato on leads; snappy low-pass funk bass; warm Rhodes stabs (`CC64` tight); dry punchy drums + glossy high-mid space |
| **`boom_bap`** | `84–96 BPM`, `4/4` | `swing_16` (`0.56–0.60` MPC 3000 pocket); Kick `0 ms`, Snare `+12–18 ms` (drunk/late), Hats `+4 ms`, Chords `+8 ms` | Minor / Dorian / Jazz-soul loops (`i9 – iv7 – bVImaj7 – V7alt`, `iiø7 – V7/vi – vi7 – V7/ii`); parallel minor-9th sample planing; bar-4/8 secondary dominant turnarounds | 2-bar & 4-bar chopped-loop feel with bar-4 drum drop/pickup and section-level sample mute/filter variation (verse stripped, chorus full horn/chop stack) | **Choked gate articulation** (abrupt sample-cut endings before snare), dusty vinyl/SP-1200 bandwidth (`80 Hz–6.8 kHz`), crunchy bus compression, tight dry room |
| **`ethio_jazz`** | `92–118 BPM`, `6/8`, `12/8`, or triplet-felt `4/4` | `compound_12_8` or `swing_8` (`0.64–0.66` triplet sway); **single unified drum+kebero clock** (Kick/Kebero bass `0 ms`, Snare/Ride `+8 ms`, Horns `+10 ms`) | **Five Against Twelve**: Melody locked strictly to 5-note *qenet* (*Tizita minor/major*, *Bati*, *Ambassel*, *Anchihoye*); Western modal jazz bed (`i6/9 – iv7 – V7sus4`, *Anchihoye* `bII`/`bV` tension) | Hypnotic 4/8-bar cyclical ostinato (krar/keys) underneath long, vocalistic, breathing horn/washint call-and-response phrases (A–A'–B–A' with 35% rest space) | *Qenet* grace-note turns (`30 ms` crushed ornaments), micro-slides on leads/strings, muted *tefaq* off-beat plucks, **spring reverb + warm mono-centered vintage room**, controlled sub (`<100 Hz` rolled off) |
| **`trap_soul`** | `72–94 BPM` (or half-time `140–160`), `4/4` | `straight_16` with subtle micro-pocket (`0.52` on hats); Kick/808 `0 ms`, Half-time Snare (beat 3) `+6 ms`, Keys/Pads `+10 ms` | Aeolian / Dorian lush melancholy (`i9 – bVImaj7 – iv9 – V7#9`, `i11 – bVII6 – bVImaj7 – v7`); suspended/add9 voicings, smooth chromatic inner voice-leading | Slow-breathing 4/8-bar harmonic drift; sparse intimate negative space in verses (40%+ melodic rest); filtered pre-chorus swell → full 808 + crisp hat-roll chorus | Wide, drenched reverb/chorus on harmony (`CC64` lush pedaling + `CC11` swells) contrasted against dry, punchy upfront kick/snare and clean carved sub-808 |
| **`house`** | `118–128 BPM`, `4/4` | `swing_16` (`0.54–0.57` Chicago/MPC shuffle on 16th hats/bass, **Kick locked `0 ms` on all 4 beats**); Open Hat on `&` (`0 ms` or `+4 ms`) | Dorian / Natural Minor (`i9 – bVII9 – bVImaj7 – v7`, parallel minor-9th/11th planing); bar-8 filter-open dominant build (`V11sus4`) | 8-bar club phrasing: additive layering (intro drums → bass entry → chord stab groove → 4-bar snare/riser build → full drop); syncopated offbeat stab hooks | Crisp rhythmic stabs (`gate=0.45–0.60`), **kick-synced sidechain pumping** on chords/pads, wide stereo chorus above `200 Hz`, mono sub below `120 Hz` |

### Tier 2 — Remaining 12 Apollo Genres (Complete 17-Genre SOT Matrix)

| Genre | Tempo & Meter | Groove Clock & Pocket | Harmonic & Modal SOT | Phrase & Articulation Idiom | Mix / Space Fingerprint |
|---|---|---|---|---|---|
| **`trap`** | `130–160 BPM` (half-time), `4/4` | `straight_16` + triplet `1/16T`/`1/32T` hi-hat rolls; Snare on beat 3 (`+4 ms`), Kick/808 `0 ms` | Dark Phrygian / Harmonic Minor (`i – bVI – V`, `i – bII – i`); sparse ominous ostinato motifs, minor 2nd/6th tension | 4-bar hypnotic dark motif with high-contrast 808/drum drops and bar-4/8 rapid hat-roll fills | Hard-hitting sub-808, crisp bright transient hats, dark cavernous reverb on melodic bells/plucks |
| **`drill`** | `138–146 BPM` (half-time), `4/4` | `straight_16` **tresillo / 3-3-2 hi-hat syncopation**; UK snare on **beat 3 & beat 4.5** (not beat 3 only!); Kick `0 ms` | Phrygian / Harmonic Minor (`i – bII – bVI – V7`); sparse gothic piano/string ostinatos | High-tension 4-bar dark loops + signature **octave pitch-bend 808 slides** on bar ends | Aggressive carved sub slides, tight dry UK snare/counter-snare, icy wide ambient pads |
| **`lofi`** | `68–86 BPM`, `4/4` | `swing_16` (`0.58–0.63` lazy drunk pocket); Snare `+15–22 ms`, Chords rolled `35–60 ms` | Jazz-derived `ii9 – V13 – Imaj9 – vi9`, modal interchange (`iv9` in major), warm Maj7/Min9 voicings | Intimate 4-bar contemplative A–A' loops with gentle chord inversions and sparse pentatonic top notes | Warm low-pass rolloff (`~5.5 kHz`), tape wobble/saturation, subtle vinyl warmth, cozy small room |
| **`rnb`** | `75–105 BPM`, `4/4` | `swing_16` (`0.54–0.58` smooth laid-back); Snare `+8 ms`, Bass `+5 ms`, Keys `+6 ms` | Major/Minor 9ths, 11ths, `13sus4`, gospel passing diminished (`#i°7`, `#iv°7`), secondary dominants (`V7/ii`, `V7/vi`) | Smooth 4/8-bar vocal-ready arcs leaving midrange center clear; expressive chord fills on bar 4& | Silky warm low-mids, glossy stereo keys/rhodes tremolo, polished plate reverb on snare/leads |
| **`neo_soul`** | `72–96 BPM`, `4/4` | `swing_16` (`0.59–0.64` unquantized Dilla/Questlove pocket); Snare `+16–22 ms`, Kick slightly early/late conversational | Non-functional & functional jazz-gospel fusion: `m11`, `maj9#11`, `7alt`, chromatic planing, backdoor `bVII9 → Imaj9`, quartal voicings | Flowing 4/8-bar harmonic storytelling with dense inner-voice movement (`CC64` pedaled Rhodes) and syncopated bass counterpoint | Warm analog saturation, intimate dry studio drums, wide lush Rhodes/clav/organ midbed |
| **`jazz`** | `95–180 BPM`, `4/4` or `3/4` | `swing_8` (`0.62–0.67` tempo-dependent ride swing — straighter at fast tempos, deeper triplet at slow); Ride `0 ms`, Bass `-4 ms` (walking pull), Comping `+8 ms` | Full functional `ii7 – V7 – Imaj7`, `iii7 – VI7 – ii7 – V7` turnarounds, tritone subs (`bII7`), altered dominants (`7b9`, `7#11`), rootless Bill Evans drop-2 voicings | 8/12/16-bar head–solo–head phrasing; walking quarter-note bass with chromatic approach tones; conversational syncopated comping + horn phrasing (`CC11` breath) | Natural acoustic stage room, wide dynamic range (`>= 10 dB`), zero sub-808 boom, organic stereo stage |
| **`rock`** | `105–148 BPM`, `4/4` | `straight_8` / `straight_16` driving pocket; Snare `-3 to +4 ms` (pushed urgency in chorus), tight kick-bass lock | Mixolydian / Minor / Major power-chord & modal progressions (`I – bVII – IV`, `i – bVI – bVII`, `I – V – vi – IV`); suspended guitar embellishments | Verse tight palm-muted drive → pre-chorus tom build → chorus open crash/power-chord lift → bridge breakdown | Punchy live room drums, midrange harmonic grit/overdrive, tight electric bass (no sub-808), wide double-tracked guitars/chords |
| **`pop`** | `96–128 BPM`, `4/4` | `straight_16` (subtle `0.52` pocket); tight grid-locked kick & snare (`0–3 ms`) | Clear diatonic hooks (`I – V – vi – IV`, `vi – IV – I – V`, `i – bVI – III – bVII`); pre-chorus `IV – V` lift | Memorable 4-bar hook symmetry (`A–A–B–A` chorus), crisp arrangement contrast (sparse verse → lifting pre-chorus → wide dense chorus) | Modern balanced full-spectrum clarity, crisp transients, controlled polished reverb |
| **`ambient`** | `55–80 BPM`, `4/4` or free | `rubato_free` (no rigid percussive grid; slow organic attack offsets `±25–60 ms`) | Lydian / Dorian / Sus2 / Add9 modal drones (`Imaj9 – II/I – IVmaj7#11`); slow 2–4 bar harmonic drift | Long evolving 8/16-bar textural swells (`CC1`/`CC11` continuous slow arcs), sparse bell/piano droplets with 65%+ space | Deep lush hall/shimmer reverb, wide stereo immersion, soft highs, near-zero percussive energy |
| **`cinematic`** | `65–115 BPM`, `4/4`, `3/4`, or `6/8` | `straight_8` / `compound_6_8` with expressive rubato at phrase cadences (`+15–30 ms` ritardando feel) | Epic Aeolian / Dorian / Harmonic Minor + **chromatic mediants** (`i – bVI – bIII – bVII`, `i – III – bVI – V`); open SATB orchestral spacing | Through-composed 8-bar rising tension arcs: ostinato cell (`spiccato` strings/harp) + soaring legato theme (`CC1`/`CC11` dramatic swells) + brass/timpani climax | Concert-hall scoring stage reverb, orchestral depth panning (`orchestral_stage.py`), huge dynamic range (`>= 10 dB`) |
| **`ethiopian_traditional`** | `85–115 BPM`, `6/8` or `12/8` | `compound_6_8` (`3+3` additive pulse); Kebero anchor `0 ms`, Krar/Masenqo heterophonic drift `±10 ms` | Pure 5-note *qenet* (*Tizita*, *Bati*, *Ambassel*, *Anchihoye*); **heterophonic** (melody + krar drone/ostinato, minimal Western triadic harmony) | Cyclical ostinato + vocalistic *azmari* call-and-response with *ingurguro* slides, rapid grace-note clusters, and sudden register drops | Dry-to-warm acoustic room, natural wood/skin/gut resonance, zero electronic sub-bass |
| **`eskista`** | `108–132 BPM`, `6/8` or `12/8` | `compound_6_8` driving shoulder-dance pulse (`3+3` energetic triplet bounce); Kebero slap accents on subdivisions `1, 4, 6` | Energetic *Bati* / *Ambassel* / *Tizita* pentatonic riffs + call-and-response vocal/washint bursts | High-momentum 2/4-bar interlocking dance cycles with intensifying kebero fills and unison rhythmic breaks | Punchy organic kebero skin transients, bright rhythmic krar strums (*tefaq*), lively communal room |

---

## 4. Atypical Instrument Translation Matrix (How Any Instrument Plays Any Genre)

When a user or Gemma 4 selects an **atypical instrument** (e.g., `cello` in `g_funk`, `harp` in `boom_bap`, `violin` in `house`, `acoustic_guitar` in `ethio_jazz`), `ArticulationTranslator` resolves the pair `(InstrumentPhysics, GenreRoleIdiom)`:

| Instrument Family | Physical Constraints | Playing a **Rhythmic/Funk/Club** Role (`g_funk`, `house`, `boom_bap`) | Playing a **Soul/Ambient/Cinematic** Role (`trap_soul`, `neo_soul`, `ambient`, `cinematic`) | Playing an **Ethiopian/Modal** Role (`ethio_jazz`, `eskista`, `ethiopian_traditional`) |
|---|---|---|---|---|
| **Bowed Strings** (`violin`, `viola`, `cello`, `strings`) | Needs `CC11` bow contour; slow natural attack unless short-gate *spiccato*/*pizzicato* | Switch to short rhythmic *spiccato*/*pizzicato* (`gate 0.40–0.55`, crisp velocity accent on swung offbeats, pitch-slide approaches); never hold flat pads | Smooth legato with `CC11` phrase arches (`70→115→78`), bow-change micro-gaps (`15 ms`), delayed `CC1` vibrato (`+180 ms`), wide SATB spacing | Emulate *masenqo* heterophony: 5-note *qenet* scale, expressive `-1/+1` semitone pitch-bend slides into phrase targets, rapid grace-note turns |
| **Plucked Strings** (`guitar`, `harp`, `krar`, `begena`, `bass_guitar`) | Natural decay envelope; chords must **strum** (`25–65 ms`), never vertical blocks | Tight percussive muted strums (`gate 0.35–0.55`), dead-note ghost picks, swung syncopation, choked loop endings for `boom_bap` | Rolled arpeggiated voicings (`40–65 ms` spread), `CC64` sympathetic bloom, gentle warm top-end | Emulate *krar* *tefaq*: cyclical 6/8 or triplet-swung pentatonic ostinatos with damped offbeat mute accents |
| **Struck Keys** (`piano`, `rhodes`, `wurlitzer`, `marimba`) | Velocity controls timbre/bark; `CC64` controls sustain bloom | Syncopated comping stabs on master swing grid, tight `CC64` release before snare hits (`boom_bap` chop), Rhodes bark accents on beat 4& | Lush `m9`/`maj9`/`13sus4` voice-led pads with chord-synced `CC64` half-pedaling (`0` lift 20 ticks before change) and gentle tremolo | Interlocking *krar*-style pentatonic ostinatos + "five against twelve" modal color chords with light spring reverb |
| **Wind & Brass** (`sax`, `trumpet`, `trombone`, `flute`, `washint`) | Monophonic (1 voice), requires **breath rests** (`>= 25%` rest per 4 bars), `CC11` breath curve | Tight horn stabs (`gate 0.35–0.50`) or funky call-and-response riffs with chromatic grace approaches and delayed vibrato | Long lyrical breathing lines with `CC11` crescendo swells, gentle vibrato, generous negative space | Emulate *washint* / Mulatu horn phrasing: *qenet* intervals, breathy grace-note flourishes, micro-bend phrase endings, call-and-response |
| **Analog & Modern Synths** (`talkbox`, `whine_lead`, `moog_bass`, `pad`, `808`) | Arbitrary range/sustain — must be *artificially constrained* to sound human | Locked to master groove clock; portamento legato on lead bends; dynamic LPF pluck envelope on bass (`CC74`) | Velocity-sensitive LPF warmth (`< 2.5 kHz`), slow `CC11`/`CC74` swells, subtle chorus width | Constrain strictly to 5-note *qenet*, moderate LPF warmth (no harsh EDM saw), breath-spaced phrases + vintage room/spring space |

---

## 5. Phased Implementation Plan (Phase B.5 — Before Phase C)

To keep changes modular, testable, and zero-regression (respecting [AGENTS.md](file:///c:/dev/apollo/AGENTS.md)), implementation should proceed in **4 clean, verifiable increments** — keeping `main.py` and `juce/Source/MainComponent.cpp` untouched and delegating cleanly from `score_plan_binder.py` and `hybrid_stem_renderer.py`:

### Milestone 1 — Unified Master Groove Clock & Sync Fix (Immediate Highest Impact)
- **New module**: `multimodal_gen/groove_clock.py`
  - Implements `MasterGrooveClock` + `GENRE_GROOVE_SPECS` for all **17 genres** (`meter`, `subdivision_grid`, `swing_ratio`, per-role pocket offsets clamped to `[-12, +22] ms`).
  - Single clock function `clock.snap_and_groove(bar, beat, role, limb)` used by **every** track in `score_plan_binder.py` (drums, bass, harmony, leads, percussion).
  - Fixes the `g_funk` 8th-vs-16th swing clash and `ethio_jazz` duplicate kebero collision immediately.
- **Verification**: Symbolic groove-lock test asserting that shared rhythmic anchor beats between drums, bass, and chords stay within `<= 22 ms` (zero accidental cross-grid 50 ms flams) across all 17 genres.

### Milestone 2 — 17-Genre Diatonic & Modal Harmony Engine
- **New module**: `multimodal_gen/genre_harmony.py` (wrapping & extending `HarmonicBrain`)
  - Implements functional Roman-numeral progression grammars (`T → PD → D → T`), secondary dominants, tritone subs, modal interchange, Ethiopian *qenet* ("five against twelve"), bar-4/8 turnarounds, and section-specific harmonic contrast across all **17 genres**.
  - Auto-populates rich, section-aware progressions whenever Gemma 4 omits `chord_map` OR enriches overly static 1-chord vamps while strictly honoring explicit user/model `chord_map` chords when provided.
  - Smooth voice-leading via `HarmonicBrain.voice_lead_progression` + genre voicing spreads (`drop-2`, `rootless`, `quartal`, `open SATB`, `power-5th`).
- **Verification**: Unit tests verifying harmonic variety (unique chords per section >= 3 on non-drone genres), diatonic/modal scale compliance, turnaround presence on bar 4/8, and smooth voice-leading step distances (`mean_step <= 3.5 semitones`).

### Milestone 3 — Multi-Bar Score/Motif Engine & Instrument-Agnostic Articulation Translator
- **New modules**:
  - `multimodal_gen/phrase_composer.py`: Generates 4-bar and 8-bar `A–A'–B–A'` melodic, bass, and harmonic phrases (using `MotifGenerator` + `SectionVariationEngine`) with deliberate rest budgets (`20–45%`), antecedent/consequent cadences, call-and-response multi-lead orchestration, and 4-bar rhythmic/drum variation.
  - `multimodal_gen/articulation_translator.py`: Implements `INSTRUMENT_PHYSICS` profiles and `ArticulationTranslator` (strum spreading, *spiccato/pizzicato* vs. legato gate shaping, *qenet*/blues/jazz grace-note ornaments, `CC1`/`CC11`/`CC64`/`CC74` + pitch-bend injection).
- **Audio Engine Support**: Extend `patch_voice_synth.py` and `hybrid_stem_renderer.py` to honor MIDI `CC11` (expression), `CC1` (vibrato depth), `CC64` (sustain), `pitchwheel` slides, and genre acoustic space (room/spring/hall reverb + house sidechain pump).
- **Verification**:
  - Expressive MIDI assertions (non-zero `CC11`/`CC64`/velocity contour, melodic phrase variation entropy across bars 1–8 > threshold, zero identical 1-bar loop copies across 8+ bars).
  - **Atypical-Instrument Matrix Tests**: Render cross-genre atypical pairings (e.g., *G-Funk with cello + acoustic guitar + flute*, *Boom Bap with string quartet + harp*, *Ethio-Jazz with electric guitar + synth bass + piano*, *House with upright bass + violin*) and assert both symbolic genre-DNA compliance AND `OutputAnalyzer.passed == True`.

### Milestone 4 — Full 17-Genre Gate & Local Gemma 4 Re-Benchmark
- Expand golden fixtures & offline tests to cover **all 17 Apollo genres** (symbolic SOT metrics + `OutputAnalyzer` audio gate).
- Re-run live local Gemma 4 benchmark (`scripts/apollo_local_gguf_smoke.py --benchmark-5genres`) and human listening verification before advancing to **Phase C** (desktop `worker.py` + JUCE integration).

---

## 6. Key References Grounding This Specification

1. **Microtiming & Groove Perception**: Kilchenmann & Senn (2015), *Microtiming in Swing and Funk Affects the Body Movement Behavior of Music Expert Listeners* (*Frontiers in Psychology*); Datseris et al. (2019), *Does it swing? Microtiming deviations and swing feeling in jazz* (*PLOS ONE*); Keil (1987), *Participatory Discrepancies and the Power of Music* (*Cultural Anthropology*).
2. **Ethiopian Modal & Rhythmic Systems**: Mulatu Astatke (*"Five Against Twelve"* modal synthesis); *Qenet* pentatonic taxonomy (*Tizita*, *Bati*, *Ambassel*, *Anchihoye*) and highland *Eskista* 6/8–12/8 *kebero*/*krar*/*masenqo*/*washint* heterophonic phrasing.
3. **Functional Harmony & Computational Grammars**: Riemann functional harmony (`T–PD–D–T`), Rohrmeier (2011) generative syntax of tonal harmony, jazz/neo-soul voice-leading & substitution conventions (secondary dominants, tritone substitution, modal interchange, drop-2/rootless voicings).
4. **Disentangled Symbolic Style & Expression**: von Rütte et al. (2023), *FIGARO: Controllable Music Generation using Learned and Expert Features* (ICLR); expressive MIDI performance modeling (`CC1`/`CC11`/`CC64`/pitch-bend/bow-articulation best practices).
