-- Starter Decks, Teacher Lesson & Live Demo Room for Showoff

INSERT OR REPLACE INTO decks (id, owner_user_id, owner_name, title, mode, subject_tag, stream_url, slides_json, is_public) VALUES
(
  'deck_keynote_demo',
  'system_likulabs',
  'LikuLabs Studio',
  'Hands-Free Product Keynote',
  'presentation',
  'Product Demo',
  NULL,
  '[{"title":"Look Ma, No Clickers","subtitle":"Structured beat pacing for live demos & keynotes","notes":"Keep eye contact with the room while beats advance cleanly.","cue":"Welcome everyone — open the audience link or scan the room code to vote live."},{"title":"Semantic Slide Awareness","subtitle":"Context-aware hints, drill-downs & instant polls","notes":"Surface one focused teaching cue per slide without wall-of-text slides.","cue":"Notice how audience questions surface beside the slide rather than interrupting flow."},{"title":"Live Audience Companion","subtitle":"Polls, moderated Q&A, hand raises & live captions","notes":"Participants join via a lightweight browser link with zero app install.","cue":"Cast a vote in the live poll or drop a question below to see instant D1 + DO sync."}]',
  1
),
(
  'deck_classroom_physics',
  'system_likulabs',
  'LikuLabs Education',
  'Interactive Classroom: Sound Waves & Harmonics',
  'lesson',
  'STEM · Classroom Lesson',
  NULL,
  '[{"title":"Lesson 01: What Makes a Sound Musical?","subtitle":"Fundamental frequency vs. harmonic overtones","notes":"Ask students to raise a virtual hand when they hear the octave jump.","cue":"Objective: distinguish pure sine waves from rich acoustic overtones."},{"title":"Checkpoint: Standing Waves on a String","subtitle":"Nodes, antinodes, and why pitch doubles at half length","notes":"Launch the live comprehension check poll before moving to Lab 2.","cue":"Quick check — which harmonic cuts the vibrating string into 3 equal segments?"},{"title":"Class Discussion & Q&A","subtitle":"Submit questions anonymously or raise a hand","notes":"Pin top upvoted student questions to review together on screen.","cue":"All student Q&A and comprehension poll tallies stay saved in this lesson room."}]',
  1
),
(
  'deck_livestream_stage',
  'system_likulabs',
  'LikuLabs Live',
  'Creator Livestream & Town Hall Stage',
  'livestream',
  'Livestream Stage',
  NULL,
  '[{"title":"Live Stream Check-In","subtitle":"Welcome viewers — real-time reactions & Q&A active","notes":"Drop your stream embed or run pure interactive stage beats alongside audio/video.","cue":"Audience reactions and pinned questions synchronize across every connected viewer."},{"title":"Community AMA & Live Poll","subtitle":"Vote on the next live walkthrough topic","notes":"Use polls to steer the stream dynamically in real time.","cue":"Vote now and upvote your favorite community question."}]',
  1
);

INSERT OR REPLACE INTO live_rooms (room_code, deck_id, host_user_id, host_name, title, mode, status, active_slide_index, stream_url) VALUES
('DEMO01', 'deck_keynote_demo', 'system_likulabs', 'LikuLabs Studio', 'Hands-Free Product Keynote', 'presentation', 'live', 0, NULL),
('CLASS1', 'deck_classroom_physics', 'system_likulabs', 'LikuLabs Education', 'Interactive Classroom: Sound Waves & Harmonics', 'lesson', 'live', 0, NULL);

INSERT OR REPLACE INTO room_polls (id, room_code, question, options_json, votes_json, status) VALUES
('poll_demo_01', 'DEMO01', 'How do you plan to use Showoff first?', '["Live product demos & pitches","Interactive classroom lessons","Creator livestreams & Q&A"]', '[12,9,7]', 'open'),
('poll_class_01', 'CLASS1', 'Which harmonic divides a string into 3 equal segments?', '["1st harmonic (fundamental)","2nd harmonic (octave)","3rd harmonic (octave + fifth)"]', '[2,5,14]', 'open');

INSERT OR REPLACE INTO room_questions (id, room_code, author_name, body, upvotes, status) VALUES
('q_demo_01', 'DEMO01', 'Maya (Attendee)', 'Can teachers reuse the same lesson deck across multiple class periods?', 6, 'pinned'),
('q_demo_02', 'DEMO01', 'Jordan (Stream Host)', 'Do audience members need an account to vote or ask a question?', 4, 'open'),
('q_class_01', 'CLASS1', 'Alex (Student)', 'Why does a Rhodes electric piano sound warmer than a pure sine wave?', 5, 'pinned');

INSERT OR REPLACE INTO room_captions (id, room_code, speaker_name, text) VALUES
('cap_demo_01', 'DEMO01', 'LikuLabs Studio', 'Welcome to Showoff Live — vote in the poll or ask a question to test real-time D1 + Durable Object persistence.'),
('cap_class_01', 'CLASS1', 'LikuLabs Education', 'Today we are exploring harmonics: notice how overtones give instruments their warmth and identity.');
