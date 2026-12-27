-- Seed SiriusXM-style Apollo Radio Channels & 5 Real Apollo FluidR3_GM Showcase Tracks (idempotent upsert)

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

INSERT INTO tracks (id, creator_user_id, creator_name, title, channel_id, bpm, musical_key, duration_sec, audio_r2_key, content_type, cover_r2_key, cover_palette, notes, vote_count, play_count) VALUES
('trk_neosoul_fdorian', 'system_apollo', 'Apollo Studio', 'Velvet Dorian', 'ch_neosoul', 84, 'F Dorian', 45, 'seed/apollo-ch1-neosoul.mp3', 'audio/mpeg', NULL, 'sage', 'FluidR3_GM Rhodes Mk1, fingered electric bass, acoustic kit & warm string ensemble rendered through Apollo Live Mix.', 42, 318),
('trk_lofi_fminor', 'system_apollo', 'Apollo Studio', 'Midnight Rain Tape', 'ch_lofi', 90, 'F Minor', 45, 'seed/apollo-ch2-lofi.mp3', 'audio/mpeg', NULL, 'sky', 'Dusty boom-bap pocket layered with mellow minor-9 electric piano voicings and warm bus saturation.', 37, 274),
('trk_jazz_bbmajor', 'system_apollo', 'Apollo Studio', 'Blue Note Walk', 'ch_jazz', 90, 'Bb Major', 45, 'seed/apollo-ch3-jazz.mp3', 'audio/mpeg', NULL, 'amber', 'Walking acoustic bass, swung ride kit, and expressive jazz chord comping arranged in Apollo Piano Roll.', 29, 205),
('trk_cinematic_dmin', 'system_apollo', 'Apollo Studio', 'Horizon Overture', 'ch_cinematic', 68, 'D Minor', 45, 'seed/apollo-ch4-cinematic.mp3', 'audio/mpeg', NULL, 'violet', 'Wide orchestral string bed, timpani swells, and atmospheric room reverb crafted for film cues.', 24, 162),
('trk_chillhop_dmin', 'system_apollo', 'Apollo Studio', 'Golden Hour Bounce', 'ch_beats', 90, 'D Minor', 45, 'seed/apollo-ch5-beats.mp3', 'audio/mpeg', NULL, 'coral', '16-pad chopped drums with warm sub-bass pocket and late-afternoon synth chords.', 31, 241)
ON CONFLICT(id) DO UPDATE SET
  title = excluded.title,
  notes = excluded.notes,
  cover_palette = excluded.cover_palette;
