import React from "react";
import {act, cleanup, fireEvent, render} from "@testing-library/react";
import {afterEach, describe, expect, it, vi} from "vitest";
import Dropzone, {type DropzoneOptions, type DropzoneState, type FileError} from "./index";

afterEach(cleanup);

const textFile = (name = "match.txt") => new File([name], name, {type: "text/plain"});

function dataTransfer(files: File[]) {
  return {
    dataTransfer: {
      files,
      items: files.map(file => ({kind: "file", type: file.type, getAsFile: () => file})),
      types: ["Files"]
    }
  };
}

function clipboard(files: File[]) {
  return {
    clipboardData: {
      files,
      items: files.map(file => ({kind: "file", type: file.type, getAsFile: () => file})),
      types: ["Files"]
    }
  };
}

function deferred<T>() {
  let resolve!: (value: T) => void;
  let reject!: (reason: unknown) => void;
  const promise = new Promise<T>((res, rej) => {
    resolve = res;
    reject = rej;
  });
  return {promise, resolve, reject};
}

function setup(options: DropzoneOptions = {}) {
  let state: DropzoneState;
  const view = render(
    <Dropzone {...options} selectionMode={options.selectionMode ?? "batchQueue"}>
      {value => {
        state = value;
        return (
          <div {...value.getRootProps({"data-testid": "dropzone", "data-batches": value.batches.length})}>
            <input {...value.getInputProps()} />
          </div>
        );
      }}
    </Dropzone>
  );
  const input = view.container.querySelector("input")!;
  const dropzone = () => view.getByTestId("dropzone");
  const drop = async (files: File[]) => {
    await act(async () => {
      fireEvent.drop(dropzone(), dataTransfer(files));
    });
  };
  const paste = async (files: File[]) => {
    await act(async () => {
      fireEvent.paste(dropzone(), clipboard(files));
    });
  };
  const select = async (files: File[]) => {
    await act(async () => {
      fireEvent.change(input, {target: {files}});
    });
  };
  return {
    ...view,
    input,
    drop,
    paste,
    select,
    get state() {
      return state;
    }
  };
}

describe("useDropzone() batchQueue mode", () => {
  it("keeps the default replace mode: batches stay empty and a new selection replaces the old one", async () => {
    const first = textFile("first.txt");
    const second = textFile("second.txt");
    const view = setup({selectionMode: "replace"});

    await view.drop([first]);
    expect(view.state.batches).toEqual([]);
    expect(view.state.acceptedFiles).toEqual([first]);

    await view.drop([second]);
    expect(view.state.batches).toEqual([]);
    expect(view.state.acceptedFiles).toEqual([second]);
  });

  it("assigns a stable batch id per selection and keeps accepted/rejected files in input order", async () => {
    const ok1 = textFile("ok1.txt");
    const bad = textFile("bad.txt");
    const ok2 = textFile("ok2.txt");
    const rejectError: FileError = {code: "nope", message: "Rejected"};
    const view = setup({validator: file => (file === bad ? rejectError : null)});

    await view.drop([ok1, bad, ok2]);

    expect(view.state.batches).toHaveLength(1);
    const batch = view.state.batches[0];
    expect(batch.batchId).toMatch(/^batch-\d+$/);
    expect(batch.acceptedFiles).toEqual([ok1, ok2]);
    expect(batch.fileRejections).toEqual([{file: bad, errors: [rejectError]}]);
    // The flattened lists mirror the batch and preserve order.
    expect(view.state.acceptedFiles).toEqual([ok1, ok2]);
    expect(view.state.fileRejections).toEqual([{file: bad, errors: [rejectError]}]);

    await view.drop([textFile("other.txt")]);
    expect(view.state.batches).toHaveLength(2);
    expect(view.state.batches[1].batchId).not.toBe(batch.batchId);
  });

  it("keeps selection order when an earlier getFilesFromEvent resolves after a later batch", async () => {
    const firstRead = deferred<File[]>();
    const secondRead = deferred<File[]>();
    let call = 0;
    const getFilesFromEvent = vi.fn(() => (call++ === 0 ? firstRead.promise : secondRead.promise));
    const onDrop = vi.fn();
    const view = setup({getFilesFromEvent, onDrop});

    const firstFiles = [textFile("first.txt")];
    const secondFiles = [textFile("second.txt")];
    await view.drop(firstFiles);
    await view.drop(secondFiles);
    expect(view.state.isProcessing).toBe(true);

    // The second selection finishes first.
    await act(async () => secondRead.resolve(secondFiles));
    expect(view.state.batches.map(batch => batch.batchId)).toEqual(["batch-2"]);

    // The slow first batch resolves last but must still land first.
    await act(async () => firstRead.resolve(firstFiles));
    expect(view.state.batches.map(batch => batch.batchId)).toEqual(["batch-1", "batch-2"]);
    expect(view.state.acceptedFiles.map(file => file.name)).toEqual(["first.txt", "second.txt"]);
    expect(view.state.isProcessing).toBe(false);
    expect(onDrop).toHaveBeenNthCalledWith(1, secondFiles, [], expect.anything());
    expect(onDrop).toHaveBeenNthCalledWith(2, firstFiles, [], expect.anything());
  });

  it("keeps selection order when an earlier async validator resolves after a later batch", async () => {
    const firstValidation = deferred<FileError | null>();
    const secondValidation = deferred<FileError | null>();
    const validatorResults = [firstValidation.promise, secondValidation.promise];
    const validator = vi.fn(() => validatorResults.shift()!);
    const view = setup({validator});

    const firstFiles = [textFile("first.txt")];
    const secondFiles = [textFile("second.txt")];
    await view.drop(firstFiles);
    await view.drop(secondFiles);
    expect(view.state.isProcessing).toBe(true);

    await act(async () => secondValidation.resolve(null));
    expect(view.state.batches.map(batch => batch.batchId)).toEqual(["batch-2"]);
    expect(view.state.isProcessing).toBe(true);

    const rejectError: FileError = {code: "nope", message: "Rejected"};
    await act(async () => firstValidation.resolve(rejectError));
    expect(view.state.batches.map(batch => batch.batchId)).toEqual(["batch-1", "batch-2"]);
    expect(view.state.batches[0].fileRejections).toEqual([{file: firstFiles[0], errors: [rejectError]}]);
    expect(view.state.batches[1].acceptedFiles).toEqual(secondFiles);
    expect(view.state.isProcessing).toBe(false);
  });

  it("removeBatch revokes one committed batch without touching the others", async () => {
    const first = textFile("first.txt");
    const second = textFile("second.txt");
    const third = textFile("third.txt");
    const view = setup();

    await view.drop([first]);
    await view.drop([second]);
    await view.drop([third]);
    const [batch1, batch2, batch3] = view.state.batches;

    act(() => view.state.removeBatch(batch2.batchId));

    expect(view.state.batches.map(batch => batch.batchId)).toEqual([batch1.batchId, batch3.batchId]);
    expect(view.state.acceptedFiles).toEqual([first, third]);

    // Unknown ids and replace-mode calls are no-ops.
    act(() => view.state.removeBatch("does-not-exist"));
    expect(view.state.batches).toHaveLength(2);
  });

  it("removeBatch aborts an in-flight batch so its late result cannot be committed", async () => {
    const read = deferred<File[]>();
    const getFilesFromEvent = vi.fn(() => read.promise);
    const onDrop = vi.fn();
    const view = setup({getFilesFromEvent, onDrop});
    const files = [textFile("late.txt")];

    await view.drop(files);
    expect(view.state.isProcessing).toBe(true);

    act(() => view.state.removeBatch("batch-1"));
    expect(view.state.isProcessing).toBe(false);
    expect(view.state.batches).toEqual([]);

    await act(async () => read.resolve(files));
    expect(view.state.batches).toEqual([]);
    expect(view.state.acceptedFiles).toEqual([]);
    expect(onDrop).not.toHaveBeenCalled();
  });

  it("clearFiles revokes every batch and discards results still in flight", async () => {
    const committed = textFile("committed.txt");
    const late = textFile("late.txt");
    const read = deferred<File[]>();
    let call = 0;
    const getFilesFromEvent = vi.fn(() => (call++ === 0 ? Promise.resolve([committed]) : read.promise));
    const onDrop = vi.fn();
    const view = setup({getFilesFromEvent, onDrop});

    await view.drop([committed]);
    await view.drop([late]);
    expect(view.state.batches).toHaveLength(1);
    expect(view.state.isProcessing).toBe(true);

    act(() => view.state.clearFiles());
    expect(view.state.batches).toEqual([]);
    expect(view.state.acceptedFiles).toEqual([]);
    expect(view.state.fileRejections).toEqual([]);
    expect(view.state.isProcessing).toBe(false);
    expect(view.input.value).toBe("");

    await act(async () => read.resolve([late]));
    expect(view.state.batches).toEqual([]);
    expect(view.state.acceptedFiles).toEqual([]);
    expect(onDrop).toHaveBeenCalledTimes(1);
  });

  it("keeps same-named distinct files across batches and only dedupes the same File object within a batch", async () => {
    const view = setup();
    const a = textFile("dup.txt");
    const b = textFile("dup.txt");
    expect(a).not.toBe(b);

    // Distinct objects, identical names: both kept.
    await view.drop([a, b]);
    expect(view.state.batches[0].acceptedFiles).toEqual([a, b]);

    // The exact same object selected again in a new batch is not merged across batches.
    await view.drop([a]);
    expect(view.state.batches).toHaveLength(2);
    expect(view.state.batches[1].acceptedFiles).toEqual([a]);
    expect(view.state.acceptedFiles).toEqual([a, b, a]);

    // The exact same object repeated inside one batch collapses to one entry.
    await view.drop([a, a]);
    expect(view.state.batches[2].acceptedFiles).toEqual([a]);
  });

  it("keeps completed batches while disabled and submits no new selections until re-enabled", async () => {
    const initial = textFile("initial.txt");
    const ignored = textFile("ignored.txt");
    const afterEnable = textFile("after.txt");
    let state!: DropzoneState;
    const renderDropzone = (disabled: boolean) => (
      <Dropzone selectionMode="batchQueue" disabled={disabled}>
        {value => {
          state = value;
          return (
            <div {...value.getRootProps({"data-testid": "dropzone"})}>
              <input {...value.getInputProps()} />
            </div>
          );
        }}
      </Dropzone>
    );
    const view = render(renderDropzone(false));
    const dropzone = view.getByTestId("dropzone");
    const input = view.container.querySelector("input")!;

    await act(async () => fireEvent.drop(dropzone, dataTransfer([initial])));
    expect(input).not.toBeDisabled();

    view.rerender(renderDropzone(true));
    expect(input).toBeDisabled();
    await act(async () => fireEvent.drop(dropzone, dataTransfer([ignored])));
    await act(async () => fireEvent.paste(dropzone, clipboard([ignored])));

    // The completed batch survived the disabled period; nothing was added while disabled.
    expect(state.batches).toHaveLength(1);
    expect(state.batches[0].acceptedFiles).toEqual([initial]);

    view.rerender(renderDropzone(false));
    await act(async () => fireEvent.drop(dropzone, dataTransfer([afterEnable])));
    expect(state.batches.map(batch => batch.batchId)).toEqual(["batch-1", "batch-2"]);
    expect(state.batches[1].acceptedFiles).toEqual([afterEnable]);
  });

  it("enqueues a bubbled nested drop only once while still running both handlers' composition rules", async () => {
    const innerOnDrop = vi.fn();
    const parentOnDrop = vi.fn();
    const InnerDropzone = () => (
      <Dropzone selectionMode="batchQueue" onDrop={innerOnDrop}>
        {({getRootProps, getInputProps, batches}) => (
          <div id="inner" {...getRootProps({"data-batches": batches.length})}>
            <input {...getInputProps()} />
          </div>
        )}
      </Dropzone>
    );
    const {container} = render(
      <Dropzone selectionMode="batchQueue" onDrop={parentOnDrop}>
        {({getRootProps, getInputProps, batches}) => (
          <div id="outer" {...getRootProps({"data-batches": batches.length})}>
            <input {...getInputProps()} />
            <InnerDropzone />
          </div>
        )}
      </Dropzone>
    );
    const outer = container.querySelector("#outer")!;
    const inner = container.querySelector("#inner")!;
    const files = [textFile("nested.txt")];

    await act(async () => fireEvent.drop(inner, dataTransfer(files)));

    // Bubbling is unchanged: both handlers see the event.
    expect(innerOnDrop).toHaveBeenCalledTimes(1);
    expect(parentOnDrop).toHaveBeenCalledTimes(1);
    // But the selection was enqueued exactly once, by the inner dropzone.
    expect(inner).toHaveAttribute("data-batches", "1");
    expect(outer).toHaveAttribute("data-batches", "0");

    // A later direct drop on the parent starts its visible ids at batch-1: the shadow run above
    // must not have consumed a slot in the parent's batch sequence.
    await act(async () => fireEvent.drop(outer, dataTransfer([textFile("parent.txt")])));
    expect(outer).toHaveAttribute("data-batches", "1");
    expect(inner).toHaveAttribute("data-batches", "1");
  });

  it("still honors stopPropagation for a nested drop in batchQueue mode", async () => {
    const innerOnDrop = vi.fn((...args: unknown[]) => {
      const event = args.pop() as {stopPropagation: () => void};
      event.stopPropagation();
    });
    const parentOnDrop = vi.fn();
    const InnerDropzone = () => (
      <Dropzone selectionMode="batchQueue" onDrop={innerOnDrop}>
        {({getRootProps, getInputProps}) => (
          <div id="inner" {...getRootProps()}>
            <input {...getInputProps()} />
          </div>
        )}
      </Dropzone>
    );
    const {container} = render(
      <Dropzone selectionMode="batchQueue" onDrop={parentOnDrop}>
        {({getRootProps, getInputProps}) => (
          <div id="outer" {...getRootProps()}>
            <input {...getInputProps()} />
            <InnerDropzone />
          </div>
        )}
      </Dropzone>
    );

    await act(async () => fireEvent.drop(container.querySelector("#inner")!, dataTransfer([textFile("a.txt")])));

    expect(innerOnDrop).toHaveBeenCalledTimes(1);
    expect(parentOnDrop).not.toHaveBeenCalled();
  });

  it("creates a batch from a paste and keeps separate batches for successive pastes", async () => {
    const view = setup();
    const first = textFile("shot-1.png");
    const second = textFile("shot-2.png");

    await view.paste([first]);
    await view.paste([second]);

    expect(view.state.batches.map(batch => batch.batchId)).toEqual(["batch-1", "batch-2"]);
    expect(view.state.acceptedFiles).toEqual([first, second]);
  });

  it("creates a batch from a File System Access picker selection", async () => {
    const picker = deferred<Array<{getFile: () => Promise<File>}>>();
    window.showOpenFilePicker = vi.fn().mockReturnValue(picker.promise);
    const view = setup({useFsAccessApi: true});
    const file = textFile("picked.txt");

    act(() => fireEvent.click(view.getByTestId("dropzone")));
    await act(async () => picker.resolve([{getFile: () => Promise.resolve(file)}]));

    expect(view.state.batches).toHaveLength(1);
    expect(view.state.batches[0].acceptedFiles).toEqual([file]);
  });
  it("removeFile removes the file from its batch and drops the batch once empty", async () => {
    const first = textFile("first.txt");
    const second = textFile("second.txt");
    const view = setup();

    await view.drop([first]);
    await view.drop([second]);
    expect(view.state.batches).toHaveLength(2);

    act(() => view.state.removeFile(first));
    expect(view.state.batches.map(batch => batch.batchId)).toEqual(["batch-2"]);
    expect(view.state.acceptedFiles).toEqual([second]);

    act(() => view.state.removeFile(second));
    expect(view.state.batches).toEqual([]);
    expect(view.state.acceptedFiles).toEqual([]);
  });

  it("removeFile removes a rejected file from its batch without disturbing other batches", async () => {
    const rejectError: FileError = {code: "nope", message: "Rejected"};
    const rejected = textFile("rejected.txt");
    const accepted = textFile("accepted.txt");
    const view = setup({validator: file => (file === rejected ? rejectError : null)});

    await view.drop([rejected]);
    await view.drop([accepted]);
    expect(view.state.batches[0].fileRejections).toEqual([{file: rejected, errors: [rejectError]}]);

    act(() => view.state.removeFile(rejected));
    expect(view.state.batches.map(batch => batch.batchId)).toEqual(["batch-2"]);
    expect(view.state.fileRejections).toEqual([]);
    expect(view.state.acceptedFiles).toEqual([accepted]);
  });

  it("aborts in-flight batches on unmount so their late results fire no callbacks", async () => {
    const read = deferred<File[]>();
    const onDrop = vi.fn();
    const onError = vi.fn();
    const view = setup({getFilesFromEvent: () => read.promise, onDrop, onError});
    const files = [textFile("late.txt")];

    await view.drop(files);
    expect(view.state.isProcessing).toBe(true);

    view.unmount();
    await act(async () => read.resolve(files));
    expect(onDrop).not.toHaveBeenCalled();
    expect(onError).not.toHaveBeenCalled();
  });

  it("keeps queued batches when the native file dialog opens between selections", async () => {
    const view = setup();
    const first = textFile("first.txt");
    const second = textFile("second.txt");

    await view.drop([first]);
    act(() => view.state.open());
    await view.select([second]);

    expect(view.state.batches.map(batch => batch.batchId)).toEqual(["batch-1", "batch-2"]);
    expect(view.state.acceptedFiles).toEqual([first, second]);
  });

  it("keeps isProcessing true when the dialog opens while the first batch is still in flight", async () => {
    const read = deferred<File[]>();
    const view = setup({getFilesFromEvent: () => read.promise});
    const file = textFile("first.txt");

    await view.drop([file]);
    expect(view.state.isProcessing).toBe(true);

    act(() => view.state.open());
    expect(view.state.isProcessing).toBe(true);

    await act(async () => read.resolve([file]));
    expect(view.state.isProcessing).toBe(false);
    expect(view.state.batches.map(batch => batch.batchId)).toEqual(["batch-1"]);
  });
});
