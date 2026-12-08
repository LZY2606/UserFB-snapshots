import { LINE_TERMINATOR_RE, createLineParser } from './text-transform';
import type {
  CaptionsParserFactory,
  ParseCaptionsOptions,
  ParsedCaptionsResult,
} from './types';

async function loadParser(
  type: ParseCaptionsOptions['type'],
): Promise<CaptionsParserFactory> {
  if (typeof type === 'string') {
    switch (type) {
      case 'srt':
        return (await import('../srt/srt-parser')).default;
      case 'ssa':
      case 'ass':
        return (await import('../ssa/ssa-parser')).default;
      default:
        return (await import('../vtt/vtt-parser')).default;
    }
  }

  return type!;
}

export async function parseText(
  text: string,
  options?: ParseCaptionsOptions,
): Promise<ParsedCaptionsResult> {
  const type = options?.type ?? 'vtt';

  let result: ParsedCaptionsResult;

  const factory = await loadParser(type),
    parser = factory(),
    errors = (__DEV__ && options?.errors !== false) || !!options?.strict || !!options?.errors;

  await parser.init({
    strict: false,
    ...options,
    errors,
    type,
    cancel() {
      result = parser.done(true);
    },
  });

  let i = 1;

  const lines = text.split(LINE_TERMINATOR_RE);
  for (let j = 0; j < lines.length; j++) parser.parse(lines[j], i++);

  parser.parse('', i);
  result = parser.done(false);

  return result!;
}

export async function parseTextStream(
  stream: ReadableStream<string>,
  options?: ParseCaptionsOptions,
): Promise<ParsedCaptionsResult> {
  const type = options?.type ?? 'vtt';

  let result: ParsedCaptionsResult;

  const factory = await loadParser(type),
    reader = stream.getReader(),
    parser = factory(),
    errors = (__DEV__ && options?.errors !== false) || !!options?.strict || !!options?.errors;

  await parser.init({
    strict: false,
    ...options,
    errors,
    type,
    cancel() {
      reader.cancel();
      result = parser.done(true);
    },
  });

  let i = 1;
  while (true) {
    const { value, done } = await reader.read();

    if (done) {
      parser.parse('', i);
      result = parser.done(false);
      break;
    }

    parser.parse(value, i);
    i++;
  }

  return result!;
}

/**
 * Parses a byte stream as text. The stream is decoded and split into lines in a way that is
 * equivalent to decoding all of the bytes at once and splitting the resulting text, regardless
 * of how the input is chunked (including chunks that split a CRLF pair or a multi-byte
 * character).
 */
export async function parseTextByteStream(
  stream: ReadableStream<Uint8Array>,
  encoding: string,
  options?: ParseCaptionsOptions,
): Promise<ParsedCaptionsResult> {
  const type = options?.type ?? 'vtt';

  let result: ParsedCaptionsResult;

  const factory = await loadParser(type),
    reader = stream.getReader(),
    parser = factory(),
    errors = (__DEV__ && options?.errors !== false) || !!options?.strict || !!options?.errors,
    lines = createLineParser(encoding);

  await parser.init({
    strict: false,
    ...options,
    errors,
    type,
    cancel() {
      reader.cancel();
      result = parser.done(true);
    },
  });

  let i = 1;

  while (true) {
    const { value, done } = await reader.read();

    if (done) {
      const trailing = lines.end();
      for (let j = 0; j < trailing.length; j++) parser.parse(trailing[j], i++);
      parser.parse('', i);
      result = parser.done(false);
      break;
    }

    const chunkLines = lines.write(value);
    for (let j = 0; j < chunkLines.length; j++) parser.parse(chunkLines[j], i++);
  }

  return result!;
}
