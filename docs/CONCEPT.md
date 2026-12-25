# p4-tts-runtime

**An ESP-IDF component for low-latency, on-device speech synthesis on the ESP32-P4.**

An application selects one language backend, sends ordinary text, and receives a continuous stream of PCM audio. The runtime coordinates text segmentation, synthesis, and playback so that speech starts promptly and continues without unintended gaps, within the memory available on the board.

This document describes the intended design. The Japanese and English implementations provide the starting point for a shared runtime.

## One language per instance

The application knows which language it wants to speak. It selects a backend at build time or initialization. A device configured for Japanese should only need the Japanese models, dictionaries, and working memory.

Consider a Japanese reply containing “Apple”, “iPhone”, and “128 GB”. Those words alone give the runtime little reason to change voices. The Japanese backend can apply its own pronunciation rules and dictionary while preserving the rhythm of the sentence. If an application needs to switch languages, it decides when to do so.

Automatic language detection, mid-sentence voice switching, and keeping several models resident are outside the core design. Experiments with multiple resident engines are useful for measuring resource limits. They should impose no cost on a single-language build.

## The problem the runtime solves

A model can synthesize faster than real time overall and still leave the listener waiting. In the [Japanese prototype](https://github.com/fpt/p4-tts-runtime/commit/c91d4977c955e169ad45e66d53bf5f1ebe194098), “こんばんは。今日はどんな一日でしたか？” started playing after 0.6 seconds, then stalled for 285 milliseconds. The greeting finished before the next piece was ready.

The scheduling question is simple. **Will the next playable audio arrive before the current buffer runs out?** The answer depends on the text, the model, and the work already in flight. A fixed character count cannot capture all three.

## Responsibilities

| Layer | Owns |
| --- | --- |
| Application | Language and voice selection, incoming text, interruption policy, and the audio device |
| Runtime | Bounded queues, scheduling, lookahead, PCM buffering, cancellation, and timing measurements |
| Language backend | Normalization, pronunciation, sentence and phoneme boundaries, model limits, inference, and PCM generation |

The backend identifies linguistically safe places to split. The runtime chooses among those options according to latency and memory budgets. An application should never have to count phonemes, predict acoustic frames, or know the size of a model's inference window.

## From text to continuous speech

1. **Accept text incrementally.** Support complete messages and fragments from a streaming producer. Preserve unfinished words, numbers, and abbreviations across input boundaries. An explicit end-of-input signal releases the final phrase even without punctuation.
2. **Find a speakable unit.** Give the backend enough context to determine the reading and prosody. Let it propose sentence or phrase boundaries and refine them after phoneme conversion. If a model limit is exceeded, retry at a safe boundary or report a clear error. Never silently truncate the message.
3. **Plan the start of playback.** Prefer a short, natural opening phrase. If it would finish too soon, prepare more audio before starting or choose a longer opening unit. Waiting briefly can prevent an audible stall.
4. **Synthesize while playing.** Track queued audio in milliseconds. Compare it with the estimated time until the backend can deliver more PCM, including reading and synthesis. Update estimates from recent measurements. When the buffer is healthy, favor longer phrases that preserve prosody.
5. **Bound resource use.** Pause production when the PCM queue is full. Apply backpressure to the text producer when necessary. On cancellation, discard pending text and audio and prevent late inference results from reaching the next utterance.

## Two backends, one playback contract

| Backend | How it produces audio | Scheduling implication |
| --- | --- | --- |
| Japanese — chibi-yomi + chibi-tts | Determines a sentence's reading, then synthesizes a phrase or sentence at a time | Budget for reading and the full first synthesis unit before PCM becomes available |
| English — Leokani | Produces PCM in successive steps | Start buffering as steps complete and track the time to the next block |

Both prototypes produce 24 kHz mono PCM. The shared interface should expose the audio format, resource requirements, valid segmentation choices, and when more audio can become available. A backend that generates a whole phrase can deliver it through the same PCM interface as a streaming model.

## Adding a language

A contributor adding Chinese, Korean, French, Italian, Spanish, German, or another language should be able to reuse the queue, scheduler, playback path, and benchmarks. Each backend supplies its own reading rules, model assets, and synthesis implementation. The runtime must accommodate languages without spaces and engines that never expose phonemes.

A practical test of the abstraction is whether a new backend can be added without changing the scheduler or existing applications.

## How to evaluate the design

Measure on the target board with the application running. Report the board configuration, backend, model precision, and test text alongside the results.

- **Responsiveness** — Time from first input to first audible sample, separating time waiting for text from processing time.
- **Continuity** — Count and duration of buffer underruns, excluding intentional pauses. Include a short greeting followed by a long sentence.
- **Throughput** — Audio duration divided by processing time, including text preparation. Report voice-only timing separately.
- **Memory** — Peak internal RAM and PSRAM use, including model data, scratch space, and queued PCM.
- **Correctness** — Check for skipped or repeated words across splits, pronunciation changes at boundaries, and stale audio after cancellation.

Muse is the first integration target. The same component should serve any ESP32-P4 application that needs to speak a stream of text in its chosen language.
