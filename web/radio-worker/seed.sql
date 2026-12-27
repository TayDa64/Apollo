-- Seed SiriusXM-style Apollo Radio Channels & 5 Real Apollo FluidR3_GM Showcase Tracks + 4-Stem/MIDI Remix Kits (idempotent upsert)

INSERT INTO channels (id, channel_number, slug, name, tagline, palette, sort_order) VALUES
('ch_neosoul', 1, 'neo-soul', 'Neo-Soul & R&B', 'Warm Rhodes voicings, lush strings & late-night pocket', 'sage', 1),
('ch_lofi', 2, 'lofi', 'Lo-Fi & Chillhop', 'Dusty tape bounce, study chords & mellow keys', 'sky', 2),
('ch_jazz', 3, 'jazz', 'Jazz & Acoustic', 'Upright bass walks, brushed kits & acoustic swing', 'amber', 3),
('ch_cinematic', 4, 'cinematic', 'Cinematic & Score', 'Wide orchestral swells & emotional film cues', 'violet', 4),
('ch_beats', 5, 'beats', 'Beats & 808', 'Hard-hitting 16-pad chops & modern trap soul', 'coral', 5)
ON CONFLICT(id) DO UPDATE SET
  name = excluded.name,
  tagline = excluded.tagline,
  palette = excluded.palette,
  sort_order = excluded.sort_order;

INSERT INTO tracks (
  id, creator_user_id, creator_name, title, channel_id, bpm, musical_key, duration_sec,
  audio_r2_key, content_type, cover_r2_key, cover_palette, notes,
  midi_r2_key, stems_json, allow_remix, vote_count, play_count
) VALUES
(
  'trk_neosoul_fdorian', 'system_apollo', 'Apollo Studio', 'Velvet Dorian', 'ch_neosoul', 84, 'F Dorian', 45,
  'seed/apollo-ch1-neosoul.mp3', 'audio/mpeg', NULL, 'sage',
  'FluidR3_GM Rhodes Mk1, fingered electric bass, acoustic kit & warm string ensemble rendered through Apollo Live Mix.',
  'seed/kits/trk_neosoul_fdorian/project.mid',
  '[{"id":"drums","label":"Studio Acoustic Drums","color":"emerald","r2Key":"seed/kits/trk_neosoul_fdorian/drums.mp3","peaks":[47,52,35,33,49,14,47,54,19,39,63,14,48,52,35,38,52,14,48,48,19,35,66,100]},{"id":"bass","label":"Electric Fingered Bass","color":"cyan","r2Key":"seed/kits/trk_neosoul_fdorian/bass.mp3","peaks":[100,61,39,55,64,51,72,45,41,34,50,43,97,60,38,51,59,52,73,45,42,34,50,46]},{"id":"keys","label":"Rhodes Mk1 Keys","color":"amber","r2Key":"seed/kits/trk_neosoul_fdorian/keys.mp3","peaks":[79,60,60,80,97,79,92,62,51,81,100,81,82,57,44,57,91,77,94,62,51,80,98,78]},{"id":"melodic","label":"Warm Strings & Pad","color":"violet","r2Key":"seed/kits/trk_neosoul_fdorian/melodic.mp3","peaks":[92,99,61,56,58,48,96,98,59,55,58,46,92,99,58,55,57,46,95,100,58,53,55,45]}]',
  1, 42, 318
),
(
  'trk_lofi_fminor', 'system_apollo', 'Apollo Studio', 'Midnight Rain Tape', 'ch_lofi', 90, 'F Minor', 45,
  'seed/apollo-ch2-lofi.mp3', 'audio/mpeg', NULL, 'sky',
  'Dusty boom-bap pocket layered with mellow minor-9 electric piano voicings and warm bus saturation.',
  'seed/kits/trk_lofi_fminor/project.mid',
  '[{"id":"drums","label":"Dusty Boom-Bap Kit","color":"emerald","r2Key":"seed/kits/trk_lofi_fminor/drums.mp3","peaks":[100,81,26,50,70,14,63,70,51,50,70,24,63,70,14,50,84,14,63,70,54,48,70,54]},{"id":"bass","label":"Moog Sub Bass","color":"cyan","r2Key":"seed/kits/trk_lofi_fminor/bass.mp3","peaks":[100,56,32,27,38,35,84,70,14,38,43,31,74,53,32,28,40,36,81,67,14,40,44,32]},{"id":"keys","label":"Rhodes Mk1 Chords","color":"amber","r2Key":"seed/kits/trk_lofi_fminor/keys.mp3","peaks":[81,78,87,100,91,73,72,61,56,72,71,60,77,69,67,97,80,71,60,62,55,66,61,79]},{"id":"melodic","label":"Pad, Strings & Flute","color":"violet","r2Key":"seed/kits/trk_lofi_fminor/melodic.mp3","peaks":[37,44,58,81,80,100,42,43,41,68,69,93,39,45,46,70,69,93,44,46,41,68,67,93]}]',
  1, 37, 274
),
(
  'trk_jazz_bbmajor', 'system_apollo', 'Apollo Studio', 'Blue Note Walk', 'ch_jazz', 90, 'Bb Major', 45,
  'seed/apollo-ch3-jazz.mp3', 'audio/mpeg', NULL, 'amber',
  'Walking acoustic bass, swung ride kit, and expressive jazz chord comping arranged in Apollo Piano Roll.',
  'seed/kits/trk_jazz_bbmajor/project.mid',
  '[{"id":"drums","label":"Swung Ride Kit","color":"emerald","r2Key":"seed/kits/trk_jazz_bbmajor/drums.mp3","peaks":[30,21,19,17,22,18,29,20,18,30,24,34,30,21,19,17,20,18,32,21,19,32,52,100]},{"id":"bass","label":"Walking Upright Bass","color":"cyan","r2Key":"seed/kits/trk_jazz_bbmajor/bass.mp3","peaks":[100,47,61,73,48,14,89,54,63,75,56,52,86,48,60,71,50,14,89,53,63,74,55,51]},{"id":"keys","label":"Wurlitzer 200A Keys","color":"amber","r2Key":"seed/kits/trk_jazz_bbmajor/keys.mp3","peaks":[52,70,67,100,71,77,64,85,72,87,78,81,59,46,57,50,58,56,68,83,65,82,96,91]},{"id":"melodic","label":"Brass Horns & Strings","color":"violet","r2Key":"seed/kits/trk_jazz_bbmajor/melodic.mp3","peaks":[92,44,63,87,52,46,84,56,46,36,92,97,87,45,63,87,51,48,85,57,46,36,100,72]}]',
  1, 29, 205
),
(
  'trk_cinematic_dmin', 'system_apollo', 'Apollo Studio', 'Horizon Overture', 'ch_cinematic', 68, 'D Minor', 45,
  'seed/apollo-ch4-cinematic.mp3', 'audio/mpeg', NULL, 'violet',
  'Wide orchestral string bed, timpani swells, and atmospheric room reverb crafted for film cues.',
  'seed/kits/trk_cinematic_dmin/project.mid',
  '[{"id":"drums","label":"Orchestral Timpani","color":"emerald","r2Key":"seed/kits/trk_cinematic_dmin/drums.mp3","peaks":[52,15,61,49,14,64,52,16,14,72,46,71,54,16,63,48,14,66,53,16,14,70,70,100]},{"id":"bass","label":"Low Cello Ensemble","color":"cyan","r2Key":"seed/kits/trk_cinematic_dmin/bass.mp3","peaks":[24,47,50,43,46,59,36,72,74,47,56,100,24,49,53,44,48,61,37,74,76,47,55,96]},{"id":"keys","label":"Concert Harp","color":"amber","r2Key":"seed/kits/trk_cinematic_dmin/keys.mp3","peaks":[69,26,57,29,41,24,62,20,14,51,16,14,54,15,68,37,19,59,100,86,68,77,74,72]},{"id":"melodic","label":"Strings, Brass & Choir","color":"violet","r2Key":"seed/kits/trk_cinematic_dmin/melodic.mp3","peaks":[77,80,93,83,76,77,90,91,87,91,99,100,73,76,82,79,78,82,86,85,83,93,95,78]}]',
  1, 24, 162
),
(
  'trk_chillhop_dmin', 'system_apollo', 'Apollo Studio', 'Golden Hour Bounce', 'ch_beats', 90, 'D Minor', 45,
  'seed/apollo-ch5-beats.mp3', 'audio/mpeg', NULL, 'coral',
  '16-pad chopped drums with warm sub-bass pocket and late-afternoon synth chords.',
  'seed/kits/trk_chillhop_dmin/project.mid',
  '[{"id":"drums","label":"16-Pad Beat Kit","color":"emerald","r2Key":"seed/kits/trk_chillhop_dmin/drums.mp3","peaks":[76,67,23,40,58,14,53,58,43,40,58,21,53,58,14,37,68,14,53,58,38,38,70,100]},{"id":"bass","label":"Warm Sub Bass","color":"cyan","r2Key":"seed/kits/trk_chillhop_dmin/bass.mp3","peaks":[98,72,77,75,79,59,83,76,59,76,100,77,84,68,74,72,77,62,87,79,61,76,96,74]},{"id":"keys","label":"Rhodes Mk1 Keys","color":"amber","r2Key":"seed/kits/trk_chillhop_dmin/keys.mp3","peaks":[53,52,73,97,75,100,50,52,42,42,56,53,49,63,69,70,65,83,48,54,40,55,62,54]},{"id":"melodic","label":"Synth Pad & Flute","color":"violet","r2Key":"seed/kits/trk_chillhop_dmin/melodic.mp3","peaks":[48,72,88,96,100,71,66,65,73,72,80,79,56,64,82,84,87,67,61,67,73,75,78,60]}]',
  1, 31, 241
)
ON CONFLICT(id) DO UPDATE SET
  title = excluded.title,
  notes = excluded.notes,
  cover_palette = excluded.cover_palette,
  midi_r2_key = excluded.midi_r2_key,
  stems_json = excluded.stems_json,
  allow_remix = excluded.allow_remix;
