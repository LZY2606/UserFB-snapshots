import { VNode } from 'preact';

interface RenderStream extends ReadableStream<Uint8Array> {
	allReady: Promise<void>;
}

interface RenderToReadableStreamOptions {
	nonce?: string;
	/** Called for every render error and for every boundary left to the client by an abort. */
	onError?: (error: any) => void;
	/** Aborting hands the pending boundaries to the client and ends the stream. */
	signal?: AbortSignal;
	/**
	 * Emit stable, element-free comment markers for every Suspense boundary so
	 * `createBoundaryHandoff` can track and take over each scope. Off by
	 * default; when off the serialized output is unchanged.
	 */
	boundaryHandoff?: boolean;
}

export function renderToReadableStream<P = {}>(
	vnode: VNode<P>,
	options?: RenderToReadableStreamOptions,
	context?: any
): RenderStream;
