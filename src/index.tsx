import {fromEvent} from "file-selector";
import type {FileWithPath} from "file-selector";
import type * as React from "react";
import {forwardRef, useCallback, useEffect, useImperativeHandle, useMemo, useReducer, useRef} from "react";
import {
  acceptPropAsAcceptAttr,
  canUseFileSystemAccessAPI,
  composeEventHandlers,
  ErrorCode,
  evaluateDragFiles,
  fileAccepted,
  fileMatchSize,
  flattenAccept,
  isAbort,
  isEvtWithFiles,
  isIeOrEdge,
  isNotAllowedError,
  isThenable,
  isPropagationStopped,
  isSecurityError,
  onDocumentDragOver,
  pickerOptionsFromAccept,
  TOO_MANY_FILES_REJECTION
} from "./utils";
import type {
  Accept,
  AcceptGroup,
  DragFileRejection as UtilsDragFileRejection,
  FileError,
  ValidatorResult
} from "./utils";

export type {Accept, AcceptGroup, FileError, FileWithPath, ValidatorResult};
export {ErrorCode};

export interface DropzoneProps extends DropzoneOptions {
  children?: (state: DropzoneState) => React.ReactElement;
}

export interface FileRejection {
  file: FileWithPath;
  errors: readonly FileError[];
}

export type DragFileRejection = UtilsDragFileRejection<FileWithPath | DataTransferItem>;

/**
 * How successive drops/pastes/dialog selections relate to each other.
 *
 * - `replace` (default): every selection replaces the previous one - a new drop commits only its
 *   own files and supersedes any selection still processing.
 * - `batchQueue`: each selection is appended as an independently tracked batch with a stable
 *   {@link FileBatch.batchId}. Selections may process in parallel and commit in any order; batches
 *   always stay ordered by selection time, never by completion time. {@link DropzoneState.removeBatch}
 *   revokes a single batch, {@link DropzoneState.clearFiles} revokes them all, and a batch revoked
 *   before its async read/validation settles is dropped when the late result arrives.
 */
export type SelectionMode = "replace" | "batchQueue";

/**
 * One selection event (a drop, paste, or dialog pick) in `batchQueue` mode. Holds its accepted and
 * rejected files separately, in the order they were passed to the dropzone.
 */
export interface FileBatch {
  /** Stable id, unique per dropzone instance and assigned at selection time (before any async work). */
  batchId: string;
  acceptedFiles: readonly FileWithPath[];
  fileRejections: readonly FileRejection[];
}

type SharedProps = "multiple" | "onDragEnter" | "onDragOver" | "onDragLeave";

export type DropzoneOptions = Pick<React.HTMLProps<HTMLElement>, SharedProps> & {
  /**
   * How successive selections (drop, paste, or dialog pick) relate to each other.
   *
   * - `replace` (default): a selection replaces the previous one and supersedes any selection still
   *   processing asynchronously.
   * - `batchQueue`: every selection is appended as an independent, stable-id {@link FileBatch}.
   *   Batches process in parallel but keep their selection order no matter which finishes first, and
   *   they are revoked individually via {@link DropzoneState.removeBatch} or all at once via
   *   {@link DropzoneState.clearFiles}.
   */
  selectionMode?: SelectionMode;
  accept?: Accept | AcceptGroup[];
  minSize?: number;
  maxSize?: number;
  maxFiles?: number;
  preventDropOnDocument?: boolean;
  noClick?: boolean;
  noKeyboard?: boolean;
  noDrag?: boolean;
  noDragEventsBubbling?: boolean;
  /**
   * If true, disables paste-to-upload. By default, when the dropzone (or a focused child) receives a
   * paste that carries files - e.g. a screenshot pasted with Ctrl/Cmd+V - those files go through the
   * same `accept`/size/`validator` checks and `onDrop` callbacks as a drop. Pastes with no files
   * (plain text, etc.) are ignored and left untouched. See
   * https://github.com/react-dropzone/react-dropzone/issues/1210
   */
  noPaste?: boolean;
  disabled?: boolean;
  onDrop?: <T extends File>(acceptedFiles: T[], fileRejections: FileRejection[], event: DropEvent) => void;
  onDropAccepted?: <T extends File>(files: T[], event: DropEvent) => void;
  onDropRejected?: (fileRejections: FileRejection[], event: DropEvent) => void;
  getFilesFromEvent?: (event: DropEvent | Array<FileSystemFileHandle>) => Promise<Array<File | DataTransferItem>>;
  onFileDialogCancel?: () => void;
  onFileDialogOpen?: () => void;
  onError?: (err: Error) => void;
  /**
   * Custom validation, run once per file on drop/selection. Return `null` to accept the file, or a
   * {@link FileError} (or array of them) to reject it. May be `async` (return a `Promise`) to support
   * checks that can't run synchronously - e.g. reading image dimensions, inspecting file contents,
   * or calling an external service. While an async validator is pending, {@link DropzoneState.isProcessing}
   * is `true`, and `onDrop`/`onDropAccepted`/`onDropRejected` fire only once it settles. If the
   * validator throws or rejects, `onError` is called and the drop is discarded.
   *
   * Note: the validator never runs during a drag (a `DataTransferItem` has no name/size), so a
   * validator-configured dropzone is `isDragUnknown` until drop.
   */
  validator?: <T extends File>(file: T) => ValidatorResult | Promise<ValidatorResult>;
  /**
   * Override the message of any rejection error (built-in or custom). Called once per error;
   * receives the error and the file it belongs to and returns the message to use. Return
   * `error.message` for codes you don't want to change. Useful for localizing error messages.
   */
  getErrorMessage?: (error: FileError, file: File) => string;
  useFsAccessApi?: boolean;
  autoFocus?: boolean;
};

export type DropEvent =
  | React.DragEvent<HTMLElement>
  | React.ChangeEvent<HTMLInputElement>
  | React.ClipboardEvent<HTMLElement>
  | DragEvent
  | ClipboardEvent
  | Event;

export interface DropzoneRef {
  open: () => void;
}

export type DropzoneState = DropzoneRef & {
  isFocused: boolean;
  isDragActive: boolean;
  isDragAccept: boolean;
  isDragReject: boolean;
  isDragUnknown: boolean;
  isDragGlobal: boolean;
  isFileDialogActive: boolean;
  /**
   * `true` while a drop/selection is being processed asynchronously - i.e. while `getFilesFromEvent`
   * reads the files and/or an async {@link DropzoneOptions.validator} runs. Spans the whole pipeline,
   * from when files start being read until validation settles. When both are synchronous (the default
   * `getFilesFromEvent` with no/async-free validator) the work resolves within a microtask, so it's
   * only observable for genuinely async work. Use it to show a spinner or disable UI while processing.
   */
  isProcessing: boolean;
  /** Remove an accepted or rejected file by object identity. Does not fire drop callbacks. */
  removeFile: (file: File) => void;
  /**
   * Revoke one batch in `batchQueue` mode by its {@link FileBatch.batchId}, including a batch whose
   * read/validation is still in flight: its late result is discarded on arrival. No-op in the default
   * `replace` mode and for an unknown id. Does not fire drop callbacks.
   */
  removeBatch: (batchId: string) => void;
  /** Clear accepted/rejected files, reset the input, and discard pending processing results. */
  clearFiles: () => void;
  acceptedFiles: readonly FileWithPath[];
  fileRejections: readonly FileRejection[];
  /**
   * The per-selection batches, in selection order. Populated only in `batchQueue` mode; empty in the
   * default `replace` mode. `acceptedFiles`/`fileRejections` stay available in both modes and, in
   * queue mode, flatten the batches in the same order.
   */
  batches: readonly FileBatch[];
  /**
   * Rejections that can be determined before drop. Standard drag events expose
   * `DataTransferItem`s with a MIME type but no name or size, so extension, size, and custom
   * validator failures are only available in {@link fileRejections} after drop. In practice this
   * state can report MIME-type and surplus-file errors during a standard browser drag.
   */
  dragFileRejections: readonly DragFileRejection[];
  rootRef: React.RefObject<HTMLElement>;
  inputRef: React.RefObject<HTMLInputElement>;
  getRootProps: <T extends DropzoneRootProps>(props?: T) => T;
  getInputProps: <T extends DropzoneInputProps>(props?: T) => T;
};

export interface DropzoneRootProps extends React.HTMLAttributes<HTMLElement> {
  refKey?: string;
  [key: string]: any;
}

export interface DropzoneInputProps extends React.InputHTMLAttributes<HTMLInputElement> {
  refKey?: string;
}

/**
 * Convenience wrapper component for the `useDropzone` hook
 *
 * ```jsx
 * <Dropzone>
 *   {({getRootProps, getInputProps}) => (
 *     <div {...getRootProps()}>
 *       <input {...getInputProps()} />
 *       <p>Drag 'n' drop some files here, or click to select files</p>
 *     </div>
 *   )}
 * </Dropzone>
 * ```
 */
const Dropzone: React.ForwardRefExoticComponent<DropzoneProps & React.RefAttributes<DropzoneRef>> = forwardRef<
  DropzoneRef,
  DropzoneProps
>(({children, ...params}, ref) => {
  const {open, ...props} = useDropzone(params);

  useImperativeHandle(ref, () => ({open}), [open]);

  return <>{children?.({...props, open})}</>;
});

Dropzone.displayName = "Dropzone";

export default Dropzone;

interface DropzoneInternalState {
  isFocused: boolean;
  isFileDialogActive: boolean;
  isDragActive: boolean;
  isDragAccept: boolean;
  isDragReject: boolean;
  isDragUnknown: boolean;
  isDragGlobal: boolean;
  isProcessing: boolean;
  acceptedFiles: FileWithPath[];
  fileRejections: FileRejection[];
  dragFileRejections: DragFileRejection[];
  batches: StoredBatch[];
}

/**
 * The per-file outcome of the built-in checks plus the (resolved) custom validator, assembled in
 * setFiles before the accepted/rejected split.
 */
interface PerFileResult {
  file: FileWithPath;
  accepted: boolean;
  acceptError: FileError | null;
  sizeMatch: boolean;
  sizeError: FileError | null;
  customErrors: ValidatorResult;
}

/**
 * A batchQueue selection's stable identity. {batchId} is exposed on the committed {@link FileBatch};
 * {seq} is the monotonic selection counter the reducer uses to keep batches ordered no matter when
 * their async processing completes. A {shadow} run belongs to an ancestor dropzone whose nested
 * child already claimed the event: its pipeline still runs (so the user's onDrop callbacks fire per
 * the usual event composition) but it never commits a batch.
 */
interface BatchRef {
  batchId: string;
  seq: number;
  shadow?: boolean;
}

const initialState: DropzoneInternalState = {
  isFocused: false,
  isFileDialogActive: false,
  isDragActive: false,
  isDragAccept: false,
  isDragReject: false,
  isDragUnknown: false,
  isDragGlobal: false,
  isProcessing: false,
  acceptedFiles: [],
  fileRejections: [],
  dragFileRejections: [],
  batches: []
};

// batchQueue-mode dedup across nested dropzones. A drop/paste handled by an inner dropzone bubbles
// to ancestor roots; the marker is module-level (not per instance) so the ancestor sees the inner
// instance's mark and enqueues the selection once. WeakSet: entries die with the synthetic event.
const handledQueueEvents = new WeakSet<object>();

/**
 * A React hook that creates a drag 'n' drop area.
 *
 * ```jsx
 * function MyDropzone(props) {
 *   const {getRootProps, getInputProps} = useDropzone({
 *     onDrop: acceptedFiles => {
 *       // do something with the File objects, e.g. upload to some server
 *     }
 *   });
 *   return (
 *     <div {...getRootProps()}>
 *       <input {...getInputProps()} />
 *       <p>Drag and drop some files here, or click to select files</p>
 *     </div>
 *   )
 * }
 * ```
 */
export function useDropzone(props: DropzoneOptions = {}): DropzoneState {
  const {
    accept,
    disabled = false,
    getFilesFromEvent = fromEvent,
    maxSize = Number.POSITIVE_INFINITY,
    minSize = 0,
    multiple = true,
    maxFiles = 0,
    selectionMode = "replace",
    onDragEnter,
    onDragLeave,
    onDragOver,
    onDrop,
    onDropAccepted,
    onDropRejected,
    onFileDialogCancel,
    onFileDialogOpen,
    useFsAccessApi = false,
    autoFocus = false,
    preventDropOnDocument = true,
    noClick = false,
    noKeyboard = false,
    noDrag = false,
    noDragEventsBubbling = false,
    noPaste = false,
    onError,
    validator,
    getErrorMessage
  } = props;

  // `accept` may be a MIME->extensions map or an array of labeled groups (for the FS Access
  // picker). Flatten it to a single map for the native `<input>` and the drag/drop validators,
  // which have no concept of groups; the picker keeps the groups via `pickerTypes` below.
  const flatAccept = useMemo(() => flattenAccept(accept), [accept]);
  // `acceptAttr` keeps wildcard MIME types (e.g. `image/*`) so the drag-time
  // `isDragAccept`/`isDragReject` check can react to a file's MIME type - file names
  // (hence extensions) aren't readable during a drag.
  const acceptAttr = useMemo(() => acceptPropAsAcceptAttr(flatAccept), [flatAccept]);
  // `inputAcceptAttr` drops a wildcard MIME type when it is paired with extensions, so the
  // native picker and drop-time validation enforce the extensions instead of accepting any
  // file of that type. See https://github.com/react-dropzone/react-dropzone/issues/1220
  const inputAcceptAttr = useMemo(
    () =>
      acceptPropAsAcceptAttr(flatAccept, {
        omitWildcardMimeTypesWithExtensions: true
      }),
    [flatAccept]
  );
  const pickerTypes = useMemo(() => pickerOptionsFromAccept(accept), [accept]);

  const onFileDialogOpenCb = useMemo<(...args: any[]) => void>(
    () => (typeof onFileDialogOpen === "function" ? onFileDialogOpen : noop),
    [onFileDialogOpen]
  );
  const onFileDialogCancelCb = useMemo<(...args: any[]) => void>(
    () => (typeof onFileDialogCancel === "function" ? onFileDialogCancel : noop),
    [onFileDialogCancel]
  );

  const rootRef = useRef<HTMLElement>(null);
  const inputRef = useRef<HTMLInputElement>(null);

  const [state, dispatch] = useReducer(reducer, initialState);
  const {isFocused, isFileDialogActive} = state;

  // Mirror {isFileDialogActive} into a ref so the memoized drag handlers can read the current value
  // without being recreated (and churning getRootProps/getInputProps) every time the dialog toggles.
  const isFileDialogActiveRef = useRef(isFileDialogActive);
  isFileDialogActiveRef.current = isFileDialogActive;

  // Mirror {selectionMode} into a ref so the memoized event handlers can branch without being
  // recreated (and churning getRootProps/getInputProps) when the mode changes.
  const isBatchQueueRef = useRef(selectionMode === "batchQueue");
  isBatchQueueRef.current = selectionMode === "batchQueue";

  // Tracks the in-flight processing run - reading files (getFilesFromEvent) plus running an async
  // validator. In replace mode a newer drop/selection aborts the previous run so slow async work
  // can't resolve late and clobber the state with stale results. In batchQueue mode every batch
  // gets its own controller, keyed by its batch id, so parallel selections don't cancel each other;
  // the map also tells us whether any batch is still processing for the {isProcessing} flag.
  const processingAbortRef = useRef<AbortController | null>(null);
  const batchControllersRef = useRef<Map<string, AbortController>>(new Map());
  // Monotonic per-instance counter backing the stable, selection-ordered batch ids.
  const batchSeqRef = useRef(0);
  // Separate counter for non-committing shadow runs (nested-dropzone ancestors) so they don't leave
  // gaps in the visible batch-1, batch-2, ... ids.
  const shadowSeqRef = useRef(0);

  // A batch's identity, assigned synchronously when the selection starts (before any async work) so
  // the id is stable regardless of when the read/validation settles. {seq} fixes selection order.
  // A shadow (an ancestor of the dropzone that claimed the event) gets a distinct id space since it
  // is never committed.
  const createBatchRef = useCallback((shadow = false): BatchRef => {
    if (shadow) {
      shadowSeqRef.current += 1;
      return {batchId: `shadow-${shadowSeqRef.current}`, seq: shadowSeqRef.current, shadow};
    }
    batchSeqRef.current += 1;
    const seq = batchSeqRef.current;
    return {batchId: `batch-${seq}`, seq};
  }, []);

  // Begin a processing run and flip {isProcessing} on. With a {batchRef} (batchQueue mode) the run
  // is registered under the batch id and runs in parallel with other batches; without one (replace
  // mode) it supersedes any run still in flight. Returns the run's AbortSignal, which downstream
  // async steps check to bail if the run was revoked (superseded, batch-removed, cleared, unmounted).
  const beginProcessing = useCallback((batchRef?: BatchRef) => {
    const controller = new AbortController();
    if (batchRef) {
      batchControllersRef.current.set(batchRef.batchId, controller);
    } else {
      processingAbortRef.current?.abort();
      processingAbortRef.current = controller;
    }
    dispatch({type: "setProcessing", isProcessing: true});
    return controller.signal;
  }, []);

  // End a processing run. A superseded/revoked run (signal aborted) leaves {isProcessing} to the
  // runs that replaced it; in batchQueue mode the flag only clears once every other batch settles.
  const endProcessing = useCallback((signal: AbortSignal, batchRef?: BatchRef) => {
    if (batchRef) {
      batchControllersRef.current.delete(batchRef.batchId);
    } else if (processingAbortRef.current?.signal === signal) {
      processingAbortRef.current = null;
    }
    if (!signal.aborted) {
      dispatch({
        type: "setProcessing",
        isProcessing: processingAbortRef.current != null || batchControllersRef.current.size > 0
      });
    }
  }, []);

  // Unmounting supersedes an in-flight run the same way a newer drop/clear does: without this, a
  // slow getFilesFromEvent or validator resolves against a component that is gone and still fires
  // onDrop.
  useEffect(
    () => () => {
      processingAbortRef.current?.abort();
      batchControllersRef.current.forEach(controller => controller.abort());
      batchControllersRef.current.clear();
    },
    []
  );

  const removeFile = useCallback((file: File) => {
    dispatch({type: "removeFile", file});
  }, []);

  const removeBatch = useCallback((batchId: string) => {
    // Abort the batch's in-flight read/validation first so a late result can never resurrect it.
    batchControllersRef.current.get(batchId)?.abort();
    batchControllersRef.current.delete(batchId);
    // Recompute the processing flag: revoking the last in-flight batch must unstick isProcessing,
    // while other pending batches (or a replace-mode run) keep it true.
    const isProcessing = processingAbortRef.current != null || batchControllersRef.current.size > 0;
    dispatch({type: "removeBatch", batchId, isProcessing});
  }, []);

  const clearFiles = useCallback(() => {
    // Reuse processing cancellation so a late read or validator cannot restore cleared files.
    processingAbortRef.current?.abort();
    processingAbortRef.current = null;
    batchControllersRef.current.forEach(controller => controller.abort());
    batchControllersRef.current.clear();
    if (inputRef.current) {
      inputRef.current.value = "";
    }
    dispatch({type: "clearFiles"});
  }, []);

  const fsAccessApiWorksRef = useRef(
    typeof window !== "undefined" && window.isSecureContext && useFsAccessApi && canUseFileSystemAccessAPI()
  );

  // Update file dialog active state when the window is focused on
  const onWindowFocus = () => {
    // Execute the timeout only if the file dialog is opened in the browser
    if (!fsAccessApiWorksRef.current && isFileDialogActive) {
      setTimeout(() => {
        if (inputRef.current) {
          const {files} = inputRef.current;

          if (!files?.length) {
            dispatch({type: "closeDialog"});
            onFileDialogCancelCb();
          }
        }
      }, 300);
    }
  };
  useEffect(() => {
    window.addEventListener("focus", onWindowFocus, false);
    return () => {
      window.removeEventListener("focus", onWindowFocus, false);
    };
  }, [inputRef, isFileDialogActive, onFileDialogCancelCb, fsAccessApiWorksRef]);

  const dragTargetsRef = useRef<EventTarget[]>([]);
  const globalDragTargetsRef = useRef<EventTarget[]>([]);
  const onDocumentDrop = (event: DragEvent) => {
    // This is a document-level, bubble-phase listener, so it runs *after* the event has already
    // bubbled through the dropzone root. If the drop landed inside the root and the instance's own
    // onDrop handler already prevented the default, there's nothing left to do.
    //
    // We must NOT bail out on `contains()` alone: when the dropzone is `disabled` or has `noDrag`,
    // the root has no onDrop handler, so nothing prevents the browser's default action and the file
    // is opened in the tab. Falling through to `preventDefault()` here keeps that from happening.
    // See https://github.com/react-dropzone/react-dropzone/issues/1362
    if (rootRef.current && event.target && rootRef.current.contains(event.target as Node) && event.defaultPrevented) {
      return;
    }
    event.preventDefault();
    dragTargetsRef.current = [];
  };

  useEffect(() => {
    if (preventDropOnDocument) {
      document.addEventListener("dragover", onDocumentDragOver, false);
      document.addEventListener("drop", onDocumentDrop, false);
    }

    return () => {
      if (preventDropOnDocument) {
        document.removeEventListener("dragover", onDocumentDragOver);
        document.removeEventListener("drop", onDocumentDrop);
      }
    };
  }, [rootRef, preventDropOnDocument]);

  // Track global drag state for document-level drag events
  useEffect(() => {
    const onDocumentDragEnter = (event: DragEvent) => {
      if (event.target) {
        globalDragTargetsRef.current = [...globalDragTargetsRef.current, event.target];
      }

      if (isEvtWithFiles(event)) {
        dispatch({isDragGlobal: true, type: "setDragGlobal"});
      }
    };

    const onDocumentDragLeave = (event: DragEvent) => {
      // Only deactivate once we've left all children
      globalDragTargetsRef.current = globalDragTargetsRef.current.filter(el => el !== event.target && el !== null);

      if (globalDragTargetsRef.current.length > 0) {
        return;
      }

      dispatch({isDragGlobal: false, type: "setDragGlobal"});
    };

    const onDocumentDragEnd = () => {
      globalDragTargetsRef.current = [];
      dispatch({isDragGlobal: false, type: "setDragGlobal"});
    };

    const onDocumentDropGlobal = () => {
      globalDragTargetsRef.current = [];
      dispatch({isDragGlobal: false, type: "setDragGlobal"});
    };

    document.addEventListener("dragenter", onDocumentDragEnter, false);
    document.addEventListener("dragleave", onDocumentDragLeave, false);
    document.addEventListener("dragend", onDocumentDragEnd, false);
    document.addEventListener("drop", onDocumentDropGlobal, false);

    return () => {
      document.removeEventListener("dragenter", onDocumentDragEnter);
      document.removeEventListener("dragleave", onDocumentDragLeave);
      document.removeEventListener("dragend", onDocumentDragEnd);
      document.removeEventListener("drop", onDocumentDropGlobal);
    };
  }, [rootRef]);

  // Auto focus the root when autoFocus is true
  useEffect(() => {
    if (!disabled && autoFocus && rootRef.current) {
      rootRef.current.focus();
    }
    return () => {};
  }, [rootRef, autoFocus, disabled]);

  const onErrCb = useCallback(
    (e: Error) => {
      if (onError) {
        onError(e);
      } else {
        // Let the user know something's gone wrong if they haven't provided the onError cb.
        console.error(e);
      }
    },
    [onError]
  );

  const onDragEnterCb = useCallback(
    (event: any) => {
      event.preventDefault();
      // Persist here because we need the event later after getFilesFromEvent() is done
      event.persist?.();
      stopPropagation(event);

      // Ignore drags onto the dropzone while the file picker dialog is open: the page underneath a
      // live picker shouldn't react to (or accept) dropped files. See #1455. preventDefault() above
      // still runs so the browser doesn't try to open/navigate to a dropped file.
      if (isFileDialogActiveRef.current) {
        return;
      }

      dragTargetsRef.current = [...dragTargetsRef.current, event.target];

      if (isEvtWithFiles(event)) {
        Promise.resolve(getFilesFromEvent(event))
          .then(files => {
            if (isPropagationStopped(event) && !noDragEventsBubbling) {
              return;
            }

            // During a drag we only have DataTransferItems (MIME type, no name/size), so the
            // custom validator can't run yet - a validator-configured dropzone is "unknown" until
            // drop rather than a misleading accept/reject. The verdict and rejection details come
            // from one evaluation so the two states cannot disagree.
            const evaluation =
              files.length > 0
                ? evaluateDragFiles({
                    files: files as Array<FileWithPath | DataTransferItem>,
                    accept: acceptAttr,
                    minSize,
                    maxSize,
                    multiple,
                    maxFiles,
                    validator,
                    getErrorMessage
                  })
                : null;

            dispatch({
              isDragAccept: evaluation?.verdict === "accept",
              isDragReject: evaluation?.verdict === "reject",
              isDragUnknown: evaluation?.verdict === "unknown",
              isDragActive: true,
              dragFileRejections: evaluation?.rejections ?? [],
              type: "setDraggedFiles"
            });

            if (onDragEnter) {
              onDragEnter(event);
            }
          })
          .catch(e => onErrCb(e));
      }
    },
    [
      getFilesFromEvent,
      onDragEnter,
      onErrCb,
      noDragEventsBubbling,
      acceptAttr,
      minSize,
      maxSize,
      multiple,
      maxFiles,
      validator,
      getErrorMessage
    ]
  );

  const onDragOverCb = useCallback(
    (event: any) => {
      event.preventDefault();
      event.persist?.();
      stopPropagation(event);

      // Ignore drags over the dropzone while the file picker dialog is open. See #1455.
      if (isFileDialogActiveRef.current) {
        return false;
      }

      const hasFiles = isEvtWithFiles(event);
      if (hasFiles && event.dataTransfer) {
        try {
          event.dataTransfer.dropEffect = "copy";
        } catch {
          /* no-op */
        }
      }

      if (hasFiles && onDragOver) {
        onDragOver(event);
      }

      return false;
    },
    [onDragOver, noDragEventsBubbling]
  );

  const onDragLeaveCb = useCallback(
    (event: any) => {
      event.preventDefault();
      event.persist?.();
      stopPropagation(event);

      // Only deactivate once the dropzone and all children have been left
      const targets = dragTargetsRef.current.filter(target => rootRef.current?.contains(target as Node));
      // Make sure to remove a target present multiple times only once
      // (Firefox may fire dragenter/dragleave multiple times on the same element)
      const targetIdx = targets.indexOf(event.target);
      if (targetIdx !== -1) {
        targets.splice(targetIdx, 1);
      }
      dragTargetsRef.current = targets;
      if (targets.length > 0) {
        return;
      }

      dispatch({
        type: "setDraggedFiles",
        isDragActive: false,
        isDragAccept: false,
        isDragReject: false,
        isDragUnknown: false,
        dragFileRejections: []
      });

      if (isEvtWithFiles(event) && onDragLeave) {
        onDragLeave(event);
      }
    },
    [rootRef, onDragLeave, noDragEventsBubbling]
  );

  const setFiles = useCallback(
    async (files: FileWithPath[], event: any, signal: AbortSignal, batchRef?: BatchRef) => {
      const localizeError = (error: FileError, file: File): FileError =>
        getErrorMessage ? {...error, message: getErrorMessage(error, file)} : error;

      // In batchQueue mode only the exact same File object repeated within this batch is collapsed;
      // same-named but distinct files stay separate, and nothing is ever merged across batches.
      // Replace mode keeps the raw input untouched to preserve its existing behavior.
      const incomingFiles = batchRef ? files.filter((file, index) => files.indexOf(file) === index) : files;

      // Commit the per-file verdicts: split accepted/rejected, cap the surplus, update state and
      // fire the onDrop callbacks. Runs synchronously so nested-dropzone ordering is preserved on
      // the fast path (an onDrop handler calling stopPropagation must do so before a parent's onDrop
      // check - see the noDragEventsBubbling tests).
      const commit = (results: Array<PerFileResult>) => {
        const acceptedFiles: FileWithPath[] = [];
        const fileRejections: FileRejection[] = [];

        results.forEach(({file, accepted, acceptError, sizeMatch, sizeError, customErrors}) => {
          const valid = !customErrors || (Array.isArray(customErrors) && customErrors.length === 0);
          if (accepted && sizeMatch && valid) {
            acceptedFiles.push(file);
          } else {
            let errors: Array<FileError | null> = [acceptError, sizeError];

            if (customErrors) {
              errors = errors.concat(customErrors);
            }

            fileRejections.push({
              file,
              errors: errors.filter((e): e is FileError => e != null).map(error => localizeError(error, file))
            });
          }
        });

        // Cap the accepted files at the configured limit and reject only the surplus (the files past
        // the limit) with a too-many-files error, instead of rejecting the whole batch. The limit is 1
        // when {multiple} is false, and {maxFiles} when {multiple} is true (0 means no limit). Files
        // that already failed the per-file checks above are in {fileRejections} and don't count here.
        // See https://github.com/react-dropzone/react-dropzone/issues/1355
        // and https://github.com/react-dropzone/react-dropzone/issues/1358
        const acceptedFilesLimit = multiple ? (maxFiles >= 1 ? maxFiles : Number.POSITIVE_INFINITY) : 1;
        if (acceptedFiles.length > acceptedFilesLimit) {
          const surplusFiles = acceptedFiles.splice(acceptedFilesLimit);
          surplusFiles.forEach(file => {
            fileRejections.push({file, errors: [localizeError(TOO_MANY_FILES_REJECTION, file)]});
          });
        }

        // In replace mode this replaces the whole selection and clears isProcessing (see the
        // reducer). In batchQueue mode it appends/updates this one batch at its selection-order
        // slot; the processing flag is recomputed from the still-pending batches. A shadow run
        // (an ancestor of the dropzone that claimed the event) fires the callbacks below but must
        // never commit a batch.
        if (!batchRef?.shadow) {
          dispatch({
            acceptedFiles,
            fileRejections,
            batchRef,
            type: "setFiles"
          });
        }

        if (onDrop) {
          onDrop(acceptedFiles, fileRejections, event);
        }

        if (fileRejections.length > 0 && onDropRejected) {
          onDropRejected(fileRejections, event);
        }

        if (acceptedFiles.length > 0 && onDropAccepted) {
          onDropAccepted(acceptedFiles, event);
        }
      };

      // Run the built-in checks synchronously and invoke the validator (which may return a value or
      // a Promise). customErrors is left as-is here so we can tell sync from async below.
      const pending = incomingFiles.map(file => {
        const [accepted, acceptError] = fileAccepted(file, inputAcceptAttr);
        const [sizeMatch, sizeError] = fileMatchSize(file, minSize, maxSize);
        const customErrors = validator ? validator(file) : null;
        return {file, accepted, acceptError, sizeMatch, sizeError, customErrors};
      });

      // Callers check signal.aborted right before invoking setFiles (synchronously, no await in
      // between), so this run is guaranteed live here - the supersession guards below only matter
      // after we await the validator.

      // Fast path: no validator, or a synchronous one. Commit synchronously - no extra microtask
      // hop, so nested-dropzone ordering is preserved (an onDrop handler calling stopPropagation
      // must run before a parent's onDrop check - see the noDragEventsBubbling tests).
      if (!pending.some(({customErrors}) => isThenable(customErrors))) {
        commit(pending as Array<PerFileResult>);
        if (batchRef) {
          endProcessing(signal, batchRef);
        }
        return;
      }

      // Async path: at least one validator returned a Promise. isProcessing is already on (set when
      // the run began, before getFilesFromEvent); keep guarding against supersession while we await.
      let results: Array<PerFileResult>;
      try {
        results = await Promise.all(
          pending.map(async ({customErrors, ...rest}) => ({...rest, customErrors: await customErrors}))
        );
      } catch (e) {
        // A validator threw/rejected. If a newer run already superseded this one, let it own the
        // state; otherwise clear the processing flag and report the error via onError.
        if (!signal.aborted) {
          endProcessing(signal, batchRef);
          onErrCb(e as Error);
        }
        return;
      }

      // A newer drop/batch revocation superseded this run while we were validating - discard it.
      if (signal.aborted) {
        return;
      }

      commit(results);
      if (batchRef) {
        endProcessing(signal, batchRef);
      }
    },
    [
      dispatch,
      multiple,
      inputAcceptAttr,
      minSize,
      maxSize,
      maxFiles,
      onDrop,
      onDropAccepted,
      onDropRejected,
      validator,
      getErrorMessage,
      onErrCb,
      endProcessing
    ]
  );

  const onDropCb = useCallback(
    (event: any) => {
      event.preventDefault();
      // Persist here because we need the event later after getFilesFromEvent() is done
      event.persist?.();
      stopPropagation(event);

      dragTargetsRef.current = [];

      // Ignore a drop landing on the dropzone while the file picker dialog is open (see #1455).
      // Guard on {event.dataTransfer} so only real drag-drops are suppressed: the input's change
      // event (a file picked from the dialog) also runs through here while the dialog is still
      // flagged active, and that path must keep working. Returning before the reset below leaves
      // the dialog flag intact.
      if (isFileDialogActiveRef.current && event.dataTransfer) {
        return;
      }

      // In batchQueue mode a drop on a nested dropzone bubbles to every ancestor dropzone root.
      // stopPropagation/noDragEventsBubbling still decide whether an ancestor handler runs at all;
      // once it does, the ancestor runs the same pipeline (so its onDrop callbacks fire) but as a
      // shadow that never commits, keeping the selection to exactly one batch.
      const alreadyHandled = isBatchQueueRef.current && handledQueueEvents.has(event);
      if (isBatchQueueRef.current && !alreadyHandled) {
        handledQueueEvents.add(event);
      }

      // Clear drag state before we begin processing so beginProcessing's isProcessing isn't reset.
      // In batchQueue mode the "reset" action only clears the drag flags, not the queued batches.
      dispatch({type: "reset", queue: isBatchQueueRef.current});

      if (isEvtWithFiles(event)) {
        const batchRef = isBatchQueueRef.current ? createBatchRef(alreadyHandled) : undefined;
        // Processing spans reading the files (getFilesFromEvent) and running the validator.
        const signal = beginProcessing(batchRef);
        Promise.resolve(getFilesFromEvent(event))
          .then(files => {
            // A newer drop superseded this one (replace mode), or the batch was revoked/cleared
            // (batchQueue mode), while reading files - it no longer owns any state.
            if (signal.aborted) {
              return;
            }
            if (isPropagationStopped(event) && !noDragEventsBubbling) {
              endProcessing(signal, batchRef);
              return;
            }
            // setFiles handles validator errors internally (routing them to onError); the outer
            // catch here only fires for a getFilesFromEvent failure.
            return setFiles(files as FileWithPath[], event, signal, batchRef);
          })
          .catch(e => {
            if (!signal.aborted) {
              endProcessing(signal, batchRef);
              onErrCb(e);
            }
          });
      }
    },
    [getFilesFromEvent, setFiles, onErrCb, noDragEventsBubbling, beginProcessing, endProcessing, createBatchRef]
  );

  // Cb to add files pasted into the dropzone (e.g. a screenshot pasted with Ctrl/Cmd+V). Fires when
  // the root - or a focused descendant, so a child <textarea> works too - receives a paste. Reuses
  // the same read/validate/onDrop pipeline as a drop.
  const onPasteCb = useCallback(
    (event: any) => {
      // Only act on a paste that carries files. Bail before preventDefault() for text/other pastes
      // so pasting into a child input keeps working normally.
      if (!isEvtWithFiles(event)) {
        return;
      }
      event.preventDefault();
      // Persist here because we need the event later after getFilesFromEvent() is done
      event.persist?.();
      stopPropagation(event);

      // Same nested-dropzone rule as onDrop: an ancestor paste runs as a non-committing shadow, so
      // the selection is enqueued exactly once while both handlers' onDrop callbacks still fire.
      const alreadyHandled = isBatchQueueRef.current && handledQueueEvents.has(event);
      if (isBatchQueueRef.current && !alreadyHandled) {
        handledQueueEvents.add(event);
      }

      const batchRef = isBatchQueueRef.current ? createBatchRef(alreadyHandled) : undefined;
      // Processing spans reading the files (getFilesFromEvent) and running the validator.
      const signal = beginProcessing(batchRef);
      Promise.resolve(getFilesFromEvent(event))
        .then(files => {
          // A newer drop/paste superseded this one (replace), or the batch was revoked (queue).
          if (signal.aborted) {
            return;
          }
          if (isPropagationStopped(event) && !noDragEventsBubbling) {
            endProcessing(signal, batchRef);
            return;
          }
          return setFiles(files as FileWithPath[], event, signal, batchRef);
        })
        .catch(e => {
          if (!signal.aborted) {
            endProcessing(signal, batchRef);
            onErrCb(e);
          }
        });
    },
    [getFilesFromEvent, setFiles, onErrCb, noDragEventsBubbling, beginProcessing, endProcessing, createBatchRef]
  );

  // Fn for opening the file dialog programmatically
  const openFileDialog = useCallback(() => {
    // No point to use FS access APIs if context is not secure
    // https://developer.mozilla.org/en-US/docs/Web/Security/Secure_Contexts#feature_detection
    if (fsAccessApiWorksRef.current) {
      dispatch({type: "openDialog", queue: isBatchQueueRef.current});
      onFileDialogOpenCb();
      // https://developer.mozilla.org/en-US/docs/Web/API/window/showOpenFilePicker
      const opts = {
        multiple,
        types: pickerTypes
      };
      // Set once the user has picked file(s); processing then spans reading them (getFilesFromEvent)
      // and running the validator. Picker rejections (cancel, security) happen before this, so it
      // stays undefined there and no processing state is touched.
      let signal: AbortSignal | undefined;
      let batchRef: BatchRef | undefined;
      (window as any)
        .showOpenFilePicker(opts)
        .then((handles: any) => {
          batchRef = isBatchQueueRef.current ? createBatchRef() : undefined;
          signal = beginProcessing(batchRef);
          return getFilesFromEvent(handles);
        })
        .then((files: Array<File | DataTransferItem>) => {
          // Close the dialog as soon as we have the selection; validation runs afterwards and is
          // reflected by isProcessing rather than by keeping the dialog "active".
          dispatch({type: "closeDialog"});
          // A drop elsewhere superseded this selection while reading files - it owns isProcessing.
          if (signal!.aborted) {
            return;
          }
          return setFiles(files as FileWithPath[], null, signal!, batchRef);
        })
        .catch((e: any) => {
          // Clear any processing this run started (e.g. a getFilesFromEvent failure).
          if (signal) {
            endProcessing(signal, batchRef);
          }
          // AbortError means the user canceled
          if (isAbort(e)) {
            onFileDialogCancelCb(e);
            dispatch({type: "closeDialog"});
          } else if (isSecurityError(e) || isNotAllowedError(e)) {
            // The FS access API is unusable here: either the context forbids it (SecurityError,
            // e.g. CORS) or the browser/platform blocked the picker (NotAllowedError, e.g. Edge
            // for Business - see https://github.com/react-dropzone/react-dropzone/issues/1429).
            // Stop using it and fall back to the native <input>.
            fsAccessApiWorksRef.current = false;
            if (inputRef.current) {
              inputRef.current.value = "";
              inputRef.current.click();
            } else {
              onErrCb(
                new Error(
                  "Cannot open the file picker because the https://developer.mozilla.org/en-US/docs/Web/API/File_System_Access_API is not supported and no <input> was provided."
                )
              );
            }
          } else {
            onErrCb(e);
          }
        });
      return;
    }

    if (inputRef.current) {
      dispatch({type: "openDialog", queue: isBatchQueueRef.current});
      onFileDialogOpenCb();
      inputRef.current.value = "";
      inputRef.current.click();
    }
  }, [
    dispatch,
    onFileDialogOpenCb,
    onFileDialogCancelCb,
    useFsAccessApi,
    setFiles,
    onErrCb,
    pickerTypes,
    multiple,
    beginProcessing,
    endProcessing,
    createBatchRef
  ]);

  // Cb to open the file dialog when SPACE/ENTER occurs on the dropzone
  const onKeyDownCb = useCallback(
    (event: any) => {
      // Ignore keyboard events bubbling up the DOM tree
      if (!rootRef.current?.isEqualNode(event.target)) {
        return;
      }

      if (event.key === " " || event.key === "Enter" || event.keyCode === 32 || event.keyCode === 13) {
        event.preventDefault();
        openFileDialog();
      }
    },
    [rootRef, openFileDialog]
  );

  // Update focus state for the dropzone
  const onFocusCb = useCallback(() => {
    dispatch({type: "focus"});
  }, []);
  const onBlurCb = useCallback(() => {
    dispatch({type: "blur"});
  }, []);

  // Cb to open the file dialog when click occurs on the dropzone
  const onClickCb = useCallback(() => {
    if (noClick) {
      return;
    }

    // In IE11/Edge the file-browser dialog is blocking, therefore, use setTimeout()
    // to ensure React can handle state changes
    // See: https://github.com/react-dropzone/react-dropzone/issues/450
    if (isIeOrEdge()) {
      setTimeout(openFileDialog, 0);
    } else {
      openFileDialog();
    }
  }, [noClick, openFileDialog]);

  const composeHandler = (fn: any) => {
    return disabled ? null : fn;
  };

  const composeKeyboardHandler = (fn: any) => {
    return noKeyboard ? null : composeHandler(fn);
  };

  const composeDragHandler = (fn: any) => {
    return noDrag ? null : composeHandler(fn);
  };

  const composePasteHandler = (fn: any) => {
    return noPaste ? null : composeHandler(fn);
  };

  const stopPropagation = (event: any) => {
    if (noDragEventsBubbling) {
      event.stopPropagation();
    }
  };

  const getRootProps = useMemo(
    () =>
      ({
        refKey = "ref",
        role,
        onKeyDown,
        onFocus,
        onBlur,
        onClick,
        onDragEnter,
        onDragOver,
        onDragLeave,
        onDrop,
        onPaste,
        ...rest
      }: DropzoneRootProps = {}) => {
        const resolvedRole = typeof role === "string" && role !== "" ? role : "presentation";
        return {
          onKeyDown: composeKeyboardHandler(composeEventHandlers(onKeyDown, onKeyDownCb)),
          onFocus: composeKeyboardHandler(composeEventHandlers(onFocus, onFocusCb)),
          onBlur: composeKeyboardHandler(composeEventHandlers(onBlur, onBlurCb)),
          onClick: composeHandler(composeEventHandlers(onClick, onClickCb)),
          onDragEnter: composeDragHandler(composeEventHandlers(onDragEnter, onDragEnterCb)),
          onDragOver: composeDragHandler(composeEventHandlers(onDragOver, onDragOverCb)),
          onDragLeave: composeDragHandler(composeEventHandlers(onDragLeave, onDragLeaveCb)),
          onDrop: composeDragHandler(composeEventHandlers(onDrop, onDropCb)),
          onPaste: composePasteHandler(composeEventHandlers(onPaste, onPasteCb)),
          role: resolvedRole,
          [refKey]: rootRef,
          ...(!disabled && !noKeyboard ? {tabIndex: 0} : {}),
          ...(disabled && resolvedRole !== "presentation" && resolvedRole !== "none" ? {"aria-disabled": true} : {}),
          ...rest
        };
      },
    [
      rootRef,
      onKeyDownCb,
      onFocusCb,
      onBlurCb,
      onClickCb,
      onDragEnterCb,
      onDragOverCb,
      onDragLeaveCb,
      onDropCb,
      onPasteCb,
      noKeyboard,
      noDrag,
      noPaste,
      disabled
    ]
  );

  const onInputElementClick = useCallback((event: any) => {
    event.stopPropagation();
  }, []);

  const getInputProps = useMemo(
    () =>
      ({refKey = "ref", onChange, onClick, ...rest}: DropzoneInputProps = {}) => {
        const inputProps = {
          accept: inputAcceptAttr,
          disabled,
          multiple,
          type: "file",
          "aria-label": "file upload",
          // Hide the input without taking it out of flow. A visually-hidden input with
          // {position: absolute} makes the browser scroll the page to it whenever it gets
          // focus (e.g. inside a collapsed accordion), see #1413. Keeping it in flow as a
          // zero-size, transparent block avoids that while staying focusable so a {required}
          // input still triggers form validation, see #1268. Don't use {display: none} or
          // {visibility: hidden}: those make the input unfocusable and reintroduce #1268.
          // WebKit ignores {width: 0} in the intrinsic width of a file input, so {maxWidth: 0}
          // keeps it from widening a shrink-to-fit parent in Safari.
          style: {
            border: 0,
            display: "block",
            height: 0,
            margin: 0,
            maxWidth: 0,
            opacity: 0,
            overflow: "hidden",
            padding: 0,
            width: 0
          },
          onChange: composeHandler(composeEventHandlers(onChange, onDropCb)),
          onClick: composeHandler(composeEventHandlers(onClick, onInputElementClick)),
          tabIndex: -1,
          [refKey]: inputRef
        };

        return {
          ...inputProps,
          ...rest
        };
      },
    [inputRef, accept, multiple, onDropCb, disabled]
  );

  return {
    ...state,
    isFocused: isFocused && !disabled,
    // Strip the internal ordering {seq}; the public shape only carries the stable batch id.
    batches: state.batches.map(({batchId, acceptedFiles, fileRejections}) => ({
      batchId,
      acceptedFiles,
      fileRejections
    })),
    getRootProps,
    getInputProps,
    rootRef,
    inputRef,
    removeFile,
    removeBatch,
    clearFiles,
    open: composeHandler(openFileDialog)
  } as unknown as DropzoneState;
}

function reducer(state: DropzoneInternalState, action: any): DropzoneInternalState {
  switch (action.type) {
    case "focus":
      return {
        ...state,
        isFocused: true
      };
    case "blur":
      return {
        ...state,
        isFocused: false
      };
    case "openDialog":
      return {
        ...initialState,
        ...preserveSelection(state),
        // A batch still processing when the dialog opens must keep the flag, even if it has not
        // committed yet (so there is nothing in {batches} for preserveSelection to hold onto).
        isProcessing: action.queue ? state.isProcessing : false,
        isFileDialogActive: true
      };
    case "closeDialog":
      return {
        ...state,
        isFileDialogActive: false
      };
    case "setDraggedFiles":
      return {
        ...state,
        isDragActive: action.isDragActive,
        isDragAccept: action.isDragAccept,
        isDragReject: action.isDragReject,
        isDragUnknown: action.isDragUnknown,
        dragFileRejections: action.dragFileRejections
      };
    case "setProcessing":
      return {
        ...state,
        isProcessing: action.isProcessing
      };
    case "setFiles":
      // batchQueue: insert this batch at its selection-order slot and re-flatten the combined lists.
      // A late-finishing batch therefore lands before the batches selected after it, never after.
      if (action.batchRef) {
        const {batchId, seq} = action.batchRef as BatchRef;
        const batches = insertBatch(state.batches as StoredBatch[], {
          batchId,
          seq,
          acceptedFiles: action.acceptedFiles,
          fileRejections: action.fileRejections
        });
        return {
          ...state,
          batches,
          acceptedFiles: flattenAccepted(batches),
          fileRejections: flattenRejections(batches),
          dragFileRejections: [],
          isDragReject: false,
          isDragUnknown: false
        };
      }
      return {
        ...state,
        acceptedFiles: action.acceptedFiles,
        fileRejections: action.fileRejections,
        dragFileRejections: [],
        isProcessing: false,
        isDragReject: false,
        isDragUnknown: false
      };
    case "removeFile": {
      const acceptedFiles = state.acceptedFiles.filter(file => file !== action.file);
      const fileRejections = state.fileRejections.filter(({file}) => file !== action.file);
      // Drop a batch once its last file is gone so removed batches don't linger as empty groups.
      const batches = (state.batches as StoredBatch[])
        .map(batch => ({
          ...batch,
          acceptedFiles: batch.acceptedFiles.filter(file => file !== action.file),
          fileRejections: batch.fileRejections.filter(({file}) => file !== action.file)
        }))
        .filter(batch => batch.acceptedFiles.length > 0 || batch.fileRejections.length > 0);
      return {
        ...state,
        acceptedFiles,
        fileRejections,
        batches
      };
    }
    case "removeBatch": {
      // The batch may have no committed entry yet (revoked while still processing), so don't
      // early-return on an unchanged list: the isProcessing update still has to land.
      const batches = (state.batches as StoredBatch[]).filter(batch => batch.batchId !== action.batchId);
      return {
        ...state,
        batches,
        acceptedFiles: flattenAccepted(batches),
        fileRejections: flattenRejections(batches),
        isProcessing: action.isProcessing
      };
    }
    case "clearFiles":
      return {
        ...state,
        acceptedFiles: [],
        fileRejections: [],
        batches: [],
        isProcessing: false
      };
    case "setDragGlobal":
      return {
        ...state,
        isDragGlobal: action.isDragGlobal
      };
    case "reset":
      // The drop path dispatches this to clear drag flags before processing. Replace mode has no
      // batches, so it keeps the full reset; batchQueue mode must not touch the queued selections or
      // an in-flight batch's processing flag.
      if (!action.queue) {
        return {...initialState};
      }
      return {...initialState, ...preserveSelection(state), isProcessing: state.isProcessing};
    default:
      return state;
  }
}

/**
 * A {@link FileBatch} with its monotonic selection sequence attached for ordering. The seq field
 * is internal: the hook strips it before exposing {batches} on {@link DropzoneState}.
 */
interface StoredBatch extends FileBatch {
  seq: number;
}

function preserveSelection(state: DropzoneInternalState): Partial<DropzoneInternalState> {
  if (state.batches.length === 0) {
    return {};
  }
  return {
    batches: state.batches,
    acceptedFiles: state.acceptedFiles,
    fileRejections: state.fileRejections
  };
}

/**
 * Insert a freshly committed batch in {seq} (selection) order. Every batch id is created once per
 * selection event and a revoked batch's commit is aborted before it reaches here, so commits are
 * always inserts - never updates - and insertion keeps late-finishing batches in selection order.
 */
function insertBatch(batches: StoredBatch[], next: StoredBatch): StoredBatch[] {
  const copy: StoredBatch[] = [];
  let inserted = false;
  for (const batch of batches) {
    if (!inserted && batch.seq > next.seq) {
      copy.push(next);
      inserted = true;
    }
    copy.push(batch);
  }
  if (!inserted) {
    copy.push(next);
  }
  return copy;
}

function flattenAccepted(batches: readonly StoredBatch[]): FileWithPath[] {
  return batches.flatMap(batch => batch.acceptedFiles);
}

function flattenRejections(batches: readonly StoredBatch[]): FileRejection[] {
  return batches.flatMap(batch => batch.fileRejections);
}

function noop() {}
