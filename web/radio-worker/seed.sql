-- Seed SiriusXM-style Apollo Radio Channels & 5 Real Apollo FluidR3_GM Showcase Tracks

INSERT OR REPLACE INTO channels (id, channel_number, slug, name, tagline, palette, sort_order) VALUES
('ch_neosoul', 1, 'neo-soul', 'Neo-Soul & R&B', 'Warm Rhodes voicings, lush strings & late-night pocket', 'sage', 1),
('ch_lofi', 2, 'lofi', 'Lo-Fi & Chillhop', 'Dusty tape bounce, study chords & mellow keys', 'sky', 2),
('ch_jazz', 3, 'jazz', 'Jazz & Acoustic', 'Upright bass walks, brushed kits & acoustic swing', 'amber', 3),
('ch_cinematic', 4, 'cinematic', 'Cinematic & Score', 'Wide orchestral swells & emotional film cues', 'violet', 4),
('ch_beats', 5, 'beats', 'Beats & 808', 'Hard-hitting 16-pad chops & modern trap soul', 'coral', 5);

INSERT OR REPLACE INTO tracks (id, creator_user_id, creator_name, title, channel_id, bpm, musical_key, duration_sec, audio_r2_key, content_type, cover_palette, vote_count, play_count) VALUES
('trk_neosoul_fdorian', 'system_apollo', 'Apollo Studio', 'Velvet Dorian (84 BPM)', 'ch_neosoul', 84, 'F Dorian', 45, 'seed/apollo-ch1-neosoul.mp3', 'audio/mpeg', 'sage', 42, 318),
('trk_lofi_fminor', 'system_apollo', 'Apollo Studio', 'Midnight Rain Tape (90 BPM)', 'ch_lofi', 90, 'F Minor', 45, 'seed/apollo-ch2-lofi.mp3', 'audio/mpeg', 'sky', 37, 274),
('trk_jazz_bbmajor', 'system_apollo', 'Apollo Studio', 'Blue Note Walk (90 BPM)', 'ch_jazz', 90, 'Bb Major', 45, 'seed/apollo-ch3-jazz.mp3', 'audio/mpeg', 'amber', 29, 205),
('trk_cinematic_dmin', 'system_apollo', 'Apollo Studio', 'Horizon Overture (68 BPM)', 'ch_cinematic', 68, 'D Minor', 45, 'seed/apollo-ch4-cinematic.mp3', 'audio/mpeg', 'violet', 24, 162),
('trk_chillhop_dmin', 'system_apollo', 'Apollo Studio', 'Golden Hour Bounce (90 BPM)', 'ch_beats', 90, 'D Minor', 45, 'seed/apollo-ch5-beats.mp3', 'audio/mpeg', 'coral', 31, 241);
