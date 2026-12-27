/**
 * Showoff AI Helpers — Gemini 2.5 Flash integration with deterministic grounded fallbacks.
 * Zero mandatory API key requirement: works offline / in zero-secret test environments.
 */

export interface AiSlideOutput {
  id: string;
  kind: "authored-slide";
  template: "title" | "title-body" | "image-caption" | "two-column" | "code-focus" | "notes-only";
  title: string;
  subtitle: string;
  body: string;
  bullets: string[];
  code?: string;
  notes: string;
  cue: string;
}

export interface OutlineToDeckResult {
  ok: true;
  source: "gemini" | "fallback";
  title: string;
  slides: AiSlideOutput[];
}

export interface AskSubjectResult {
  ok: true;
  source: "gemini" | "fallback";
  answer: string;
  groundedOn: {
    slideTitle: string;
    hasNotes: boolean;
    deckTitle: string;
  };
  canEscalate: true;
}

export interface ParseSlideRegion {
  label: string;
  x: number;
  y: number;
  width: number;
  height: number;
  importance: number;
}

export interface ParseSlideResult {
  semanticLabels: string[];
  importanceScore: number;
  regions: ParseSlideRegion[];
}

const GEMINI_MODEL = "gemini-2.5-flash";

async function callGeminiJson<T>(
  apiKey: string,
  parts: Array<Record<string, unknown>>,
  timeoutMs = 12000
): Promise<T | null> {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeoutMs);
  try {
    const endpoint = `https://generativelanguage.googleapis.com/v1beta/models/${GEMINI_MODEL}:generateContent?key=${encodeURIComponent(
      apiKey
    )}`;
    const res = await fetch(endpoint, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      signal: controller.signal,
      body: JSON.stringify({
        contents: [{ role: "user", parts }],
        generationConfig: {
          responseMimeType: "application/json",
          temperature: 0.4,
        },
      }),
    });
    if (!res.ok) return null;
    const payload = (await res.json()) as {
      candidates?: Array<{
        content?: { parts?: Array<{ text?: string }> };
      }>;
    };
    const text = payload?.candidates?.[0]?.content?.parts?.[0]?.text;
    if (!text) return null;
    return JSON.parse(text) as T;
  } catch {
    return null;
  } finally {
    clearTimeout(timer);
  }
}

async function callGeminiText(
  apiKey: string,
  systemInstruction: string,
  prompt: string,
  timeoutMs = 12000
): Promise<string | null> {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeoutMs);
  try {
    const endpoint = `https://generativelanguage.googleapis.com/v1beta/models/${GEMINI_MODEL}:generateContent?key=${encodeURIComponent(
      apiKey
    )}`;
    const res = await fetch(endpoint, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      signal: controller.signal,
      body: JSON.stringify({
        systemInstruction: { parts: [{ text: systemInstruction }] },
        contents: [{ role: "user", parts: [{ text: prompt }] }],
        generationConfig: { temperature: 0.35 },
      }),
    });
    if (!res.ok) return null;
    const payload = (await res.json()) as {
      candidates?: Array<{
        content?: { parts?: Array<{ text?: string }> };
      }>;
    };
    const text = payload?.candidates?.[0]?.content?.parts?.[0]?.text?.trim();
    return text || null;
  } catch {
    return null;
  } finally {
    clearTimeout(timer);
  }
}

function normalizeAiSlide(raw: Record<string, unknown>, idx: number): AiSlideOutput {
  const validTemplates = new Set([
    "title",
    "title-body",
    "image-caption",
    "two-column",
    "code-focus",
    "notes-only",
  ]);
  const rawTemplate = String(raw.template || "");
  const hasCode = typeof raw.code === "string" && raw.code.trim().length > 0;
  const template = (
    validTemplates.has(rawTemplate)
      ? rawTemplate
      : idx === 0
        ? "title"
        : hasCode
          ? "code-focus"
          : "title-body"
  ) as AiSlideOutput["template"];
  const bullets = Array.isArray(raw.bullets)
    ? raw.bullets.map((b) => String(b || "").trim()).filter(Boolean).slice(0, 6)
    : [];
  const slide: AiSlideOutput = {
    id: `slide_${idx + 1}_${crypto.randomUUID().slice(0, 6)}`,
    kind: "authored-slide",
    template,
    title: String(raw.title || `Slide ${idx + 1}`).trim().slice(0, 140) || `Slide ${idx + 1}`,
    subtitle: String(raw.subtitle || "").trim().slice(0, 220),
    body: String(raw.body || "").trim().slice(0, 1200),
    bullets,
    notes: String(raw.notes || "").trim().slice(0, 800),
    cue: String(raw.cue || "").trim().slice(0, 240),
  };
  if (hasCode) {
    slide.code = String(raw.code).slice(0, 2000);
  }
  return slide;
}

function buildDeterministicOutlineDeck(
  topic: string,
  outline: string,
  mode: string,
  slideCount: number
): OutlineToDeckResult {
  const cleanTopic = topic.trim() || "Untitled Presentation";
  const count = Math.max(2, Math.min(12, Math.floor(slideCount || 5)));
  const outlineLines = outline
    .split(/\r?\n/)
    .map((line) => line.replace(/^[\s\-*#\d.)]+/, "").trim())
    .filter((line) => line.length >= 2);

  const slides: AiSlideOutput[] = [];
  const modeLabel =
    mode === "lesson"
      ? "Interactive Lesson"
      : mode === "livestream"
        ? "Livestream Stage"
        : "Live Presentation";

  if (outlineLines.length >= 2) {
    const selected = outlineLines.slice(0, count);
    selected.forEach((line, idx) => {
      const [head, ...rest] = line.split(/[:\-–—]/);
      const slideTitle = (head || line).trim().slice(0, 120);
      const detail = rest.join(":").trim();
      slides.push(
        normalizeAiSlide(
          {
            template: idx === 0 ? "title" : "title-body",
            title: slideTitle,
            subtitle: idx === 0 ? `${cleanTopic} · ${modeLabel}` : detail || `Key focus from ${cleanTopic}`,
            body:
              detail ||
              `Core walkthrough of ${slideTitle} within ${cleanTopic}. Invite audience questions in Ask Subject AI or Ask Presenter.`,
            bullets: [
              `Context: ${slideTitle}`,
              detail ? `Takeaway: ${detail}` : `Practical application in ${cleanTopic}`,
              mode === "lesson" ? "Quick comprehension check with the class" : "Live audience Q&A checkpoint",
            ],
            notes: `Speak clearly to "${slideTitle}". Pause after the key takeaway so participants can react or ask questions.`,
            cue: idx === selected.length - 1 ? "Open floor for final Q&A and poll wrap-up." : `Transition to next beat after ${slideTitle}.`,
          },
          idx
        )
      );
    });
    return { ok: true, source: "fallback", title: cleanTopic, slides };
  }

  const blueprint: Array<{
    template: AiSlideOutput["template"];
    title: string;
    subtitle: string;
    body: string;
    bullets: string[];
    notes: string;
    cue: string;
  }> = [
    {
      template: "title",
      title: cleanTopic,
      subtitle: `${modeLabel} · Structured walkthrough & live Q&A`,
      body: `Welcome to ${cleanTopic}. Follow along on the live slide canvas and use Ask Subject AI or Ask Presenter anytime.`,
      bullets: [
        "Core problem & why it matters now",
        "Key principles & live visual walkthrough",
        "Interactive Q&A and takeaways",
      ],
      notes: `Open with a concise hook explaining why ${cleanTopic} matters to everyone in the room.`,
      cue: "Welcome attendees and confirm everyone can see the live room code.",
    },
    {
      template: "title-body",
      title: `Foundations of ${cleanTopic}`,
      subtitle: "Shared vocabulary and mental model",
      body: `Establish the baseline concepts behind ${cleanTopic} before diving into examples and edge cases.`,
      bullets: [
        "Essential terminology and building blocks",
        "Common misconceptions to watch out for",
        "How each component fits into the bigger picture",
      ],
      notes: `Check the room for questions on fundamentals before moving into deeper mechanics.`,
      cue: "Ask participants to raise a hand or submit a quick question if anything needs clarification.",
    },
    {
      template: "two-column",
      title: `How ${cleanTopic} Works in Practice`,
      subtitle: "Architecture, workflow, and real-world trade-offs",
      body: `Compare standard approaches against best-practice execution when applying ${cleanTopic}.`,
      bullets: [
        "Step-by-step execution flow",
        "Key trade-offs and design choices",
        "Measurable impact and feedback loops",
      ],
      notes: `Walk through a concrete example slowly, highlighting why the trade-off matters.`,
      cue: "Consider launching a quick comprehension poll on this slide.",
    },
    {
      template: "title-body",
      title: `Live Checkpoint & Applied Example`,
      subtitle: `Putting ${cleanTopic} to work`,
      body: `Inspect a concrete scenario and trace how decisions affect the final outcome.`,
      bullets: [
        "Scenario setup and constraints",
        "Decision point for the audience",
        "Verified outcome and lessons learned",
      ],
      notes: `Invite audience predictions before revealing the takeaway.`,
      cue: "Pause 10 seconds for poll votes or raised hands.",
    },
    {
      template: "title-body",
      title: `Summary & Next Steps`,
      subtitle: `Key takeaways from ${cleanTopic}`,
      body: `Wrap up with actionable steps and open the floor to live questions from the queue.`,
      bullets: [
        `Primary takeaway: apply ${cleanTopic} deliberately`,
        "Review pinned questions from Ask Presenter",
        "Follow-up resources and practice prompt",
      ],
      notes: `Review the top upvoted audience questions and share final next steps.`,
      cue: "Review pinned Q&A items before closing the session.",
    },
  ];

  for (let i = 0; i < count; i++) {
    const base = blueprint[i % blueprint.length];
    const suffix = i >= blueprint.length ? ` (Part ${i + 1})` : "";
    slides.push(
      normalizeAiSlide(
        {
          ...base,
          title: `${base.title}${suffix}`,
        },
        i
      )
    );
  }

  return {
    ok: true,
    source: "fallback",
    title: cleanTopic,
    slides,
  };
}

export async function generateOutlineToDeck(
  input: { topic?: string; outline?: string; mode?: string; slideCount?: number },
  apiKey?: string
): Promise<OutlineToDeckResult> {
  const topic = String(input.topic || "").trim().slice(0, 160);
  const outline = String(input.outline || "").trim().slice(0, 4000);
  const mode =
    input.mode === "lesson" || input.mode === "livestream" ? input.mode : "presentation";
  const slideCount = Math.max(2, Math.min(12, Number(input.slideCount || 5) || 5));

  if (apiKey && apiKey.trim().length > 0) {
    const prompt = [
      `Create a structured ${mode} slide deck JSON object with keys "title" (string) and "slides" (array of ${slideCount} slide objects).`,
      `Topic: ${topic || "Derived from outline"}`,
      outline ? `Outline:\n${outline}` : "",
      `Each slide object must include: "template" ("title" | "title-body" | "two-column" | "code-focus"), "title", "subtitle", "body", "bullets" (array of 2-4 concise strings), "notes" (helpful presenter speaker notes), "cue" (short presenter action cue), and optional "code" (only if genuinely technical).`,
    ]
      .filter(Boolean)
      .join("\n\n");

    const aiData = await callGeminiJson<{ title?: string; slides?: unknown[] }>(apiKey.trim(), [
      { text: prompt },
    ]);
    if (aiData && Array.isArray(aiData.slides) && aiData.slides.length > 0) {
      const normalized = aiData.slides
        .slice(0, 12)
        .map((s, idx) => normalizeAiSlide((s || {}) as Record<string, unknown>, idx));
      return {
        ok: true,
        source: "gemini",
        title: String(aiData.title || topic || "AI Generated Deck").trim().slice(0, 140),
        slides: normalized,
      };
    }
  }

  return buildDeterministicOutlineDeck(topic || outline.split(/\r?\n/)[0] || "New Deck", outline, mode, slideCount);
}

export interface SubjectGroundingContext {
  deckTitle: string;
  subjectTag: string;
  slideTitle: string;
  slideSubtitle: string;
  slideBody: string;
  slideBullets: string[];
  slideCode: string;
  slideNotes: string;
  slideCue: string;
}

function buildDeterministicSubjectAnswer(question: string, ctx: SubjectGroundingContext): string {
  const qLower = question.toLowerCase();
  const qTokens = new Set(
    qLower
      .split(/[^a-z0-9]+/)
      .filter((t) => t.length >= 3)
  );

  const candidateSentences: string[] = [];
  if (ctx.slideSubtitle) candidateSentences.push(ctx.slideSubtitle);
  if (ctx.slideBody) {
    for (const part of ctx.slideBody.split(/(?<=[.!?])\s+/)) {
      if (part.trim()) candidateSentences.push(part.trim());
    }
  }
  for (const b of ctx.slideBullets) {
    if (b.trim()) candidateSentences.push(b.trim());
  }
  if (ctx.slideNotes) {
    for (const part of ctx.slideNotes.split(/(?<=[.!?])\s+/)) {
      if (part.trim()) candidateSentences.push(part.trim());
    }
  }
  if (ctx.slideCue) candidateSentences.push(ctx.slideCue);

  const scored = candidateSentences
    .map((sentence) => {
      const lower = sentence.toLowerCase();
      let score = 0;
      for (const tok of qTokens) {
        if (lower.includes(tok)) score += 2;
      }
      return { sentence, score };
    })
    .sort((a, b) => b.score - a.score);

  const lines: string[] = [];
  lines.push(`On "${ctx.slideTitle}" (${ctx.deckTitle}):`);

  const topMatches = scored.filter((s) => s.score > 0).slice(0, 2);
  if (topMatches.length > 0) {
    for (const m of topMatches) {
      lines.push(`• ${m.sentence}`);
    }
  } else {
    if (ctx.slideSubtitle) lines.push(`• Focus: ${ctx.slideSubtitle}`);
    if (ctx.slideBody) lines.push(`• Slide summary: ${ctx.slideBody}`);
    else if (ctx.slideBullets.length > 0) {
      lines.push(`• Key points: ${ctx.slideBullets.slice(0, 3).join("; ")}`);
    }
  }

  if (ctx.slideNotes && !topMatches.some((m) => ctx.slideNotes.includes(m.sentence))) {
    lines.push(`Presenter note context: ${ctx.slideNotes}`);
  } else if (ctx.slideCue && !ctx.slideNotes) {
    lines.push(`Session cue: ${ctx.slideCue}`);
  }

  if (ctx.slideCode) {
    lines.push(`Code context on this slide is also visible in the main frame.`);
  }

  lines.push(
    `If you'd like the presenter to elaborate live on "${question.slice(0, 80)}", click "Escalate to Presenter" below.`
  );

  return lines.join("\n\n");
}

export async function askSubjectAi(
  question: string,
  ctx: SubjectGroundingContext,
  apiKey?: string
): Promise<AskSubjectResult> {
  const hasNotes = Boolean(ctx.slideNotes.trim() || ctx.slideCue.trim());
  const groundedOn = {
    slideTitle: ctx.slideTitle || "Current Slide",
    hasNotes,
    deckTitle: ctx.deckTitle || "Live Session",
  };

  if (apiKey && apiKey.trim().length > 0) {
    const systemInstruction =
      "You are Showoff Subject AI, a calm, accurate assistant helping students and audience members understand the presenter's current slide. Ground your answer strictly in the provided slide content and speaker notes. Be concise (2-4 sentences). If the slide and notes do not fully answer the question, explain what the slide covers and suggest escalating the question to the presenter.";
    const prompt = [
      `Deck: ${groundedOn.deckTitle} (${ctx.subjectTag || "General"})`,
      `Active Slide Title: ${groundedOn.slideTitle}`,
      ctx.slideSubtitle ? `Subtitle: ${ctx.slideSubtitle}` : "",
      ctx.slideBody ? `Body: ${ctx.slideBody}` : "",
      ctx.slideBullets.length > 0 ? `Bullets:\n- ${ctx.slideBullets.join("\n- ")}` : "",
      ctx.slideCode ? `Code:\n${ctx.slideCode}` : "",
      ctx.slideNotes ? `Presenter Speaker Notes: ${ctx.slideNotes}` : "",
      ctx.slideCue ? `Presenter Cue: ${ctx.slideCue}` : "",
      `Audience Question: ${question}`,
    ]
      .filter(Boolean)
      .join("\n");

    const answer = await callGeminiText(apiKey.trim(), systemInstruction, prompt);
    if (answer) {
      return {
        ok: true,
        source: "gemini",
        answer,
        groundedOn,
        canEscalate: true,
      };
    }
  }

  return {
    ok: true,
    source: "fallback",
    answer: buildDeterministicSubjectAnswer(question, ctx),
    groundedOn,
    canEscalate: true,
  };
}

export async function parseSlideSemantics(
  input: { imageBase64?: string; slideTitle?: string; slideBody?: string; slideNotes?: string },
  apiKey?: string
): Promise<ParseSlideResult> {
  const slideTitle = String(input.slideTitle || "").trim();
  const slideBody = String(input.slideBody || "").trim();
  const slideNotes = String(input.slideNotes || "").trim();
  const rawImage = String(input.imageBase64 || "").trim();

  if (apiKey && apiKey.trim().length > 0) {
    const parts: Array<Record<string, unknown>> = [
      {
        text: `Analyze this presentation slide and return JSON with keys: "semanticLabels" (array of 2-5 short tags), "importanceScore" (number 0..1), and "regions" (array of { "label": string, "x": number, "y": number, "width": number, "height": number, "importance": number } with normalized 0..1 coordinates). Title: ${slideTitle}. Body: ${slideBody}. Notes: ${slideNotes}.`,
      },
    ];
    if (rawImage) {
      const match = rawImage.match(/^data:(image\/[a-z0-9+.-]+);base64,(.+)$/i);
      const mimeType = match ? match[1] : "image/jpeg";
      const data = match ? match[2] : rawImage;
      if (data.length > 32 && data.length < 2_000_000) {
        parts.push({ inlineData: { mimeType, data } });
      }
    }
    const aiParsed = await callGeminiJson<Partial<ParseSlideResult>>(apiKey.trim(), parts);
    if (aiParsed && Array.isArray(aiParsed.semanticLabels) && Array.isArray(aiParsed.regions)) {
      return {
        semanticLabels: aiParsed.semanticLabels.map((l) => String(l)).slice(0, 8),
        importanceScore: Math.max(0, Math.min(1, Number(aiParsed.importanceScore ?? 0.8))),
        regions: aiParsed.regions.slice(0, 6).map((r) => ({
          label: String(r?.label || "focus-area"),
          x: Math.max(0, Math.min(1, Number(r?.x ?? 0.1))),
          y: Math.max(0, Math.min(1, Number(r?.y ?? 0.1))),
          width: Math.max(0.05, Math.min(1, Number(r?.width ?? 0.8))),
          height: Math.max(0.05, Math.min(1, Number(r?.height ?? 0.25))),
          importance: Math.max(0, Math.min(1, Number(r?.importance ?? 0.8))),
        })),
      };
    }
  }

  const labels: string[] = [];
  if (slideTitle) labels.push("headline");
  if (slideBody) labels.push("core-content");
  if (slideNotes) labels.push("speaker-notes");
  if (rawImage) labels.push("visual-media");
  if (/\b(code|function|const|class|import|def|SELECT)\b/i.test(slideBody)) {
    labels.push("code-block");
  }
  if (labels.length === 0) labels.push("slide-canvas");

  const regions: ParseSlideRegion[] = [
    {
      label: slideTitle ? `Title: ${slideTitle.slice(0, 48)}` : "Header Region",
      x: 0.08,
      y: 0.08,
      width: 0.84,
      height: 0.18,
      importance: 0.92,
    },
    {
      label: rawImage ? "Visual Media Focus" : "Primary Body & Key Points",
      x: 0.08,
      y: 0.3,
      width: 0.84,
      height: 0.54,
      importance: 0.84,
    },
  ];

  return {
    semanticLabels: labels,
    importanceScore: slideTitle && (slideBody || rawImage) ? 0.88 : 0.72,
    regions,
  };
}
