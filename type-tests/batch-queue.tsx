import Dropzone, {useDropzone} from "../src";
import type {FileBatch, SelectionMode} from "../src";

// The mode union and batch shape are part of the public API.
const mode: SelectionMode = "batchQueue";

export function BatchQueueHook() {
  const {batches, removeBatch, clearFiles, removeFile} = useDropzone({selectionMode: mode});

  const batch: FileBatch | undefined = batches[0];
  if (batch) {
    // @ts-expect-error batch ids are strings, not numbers.
    removeBatch(1);
    removeBatch(batch.batchId);
  }
  clearFiles();
  removeFile(new File([], "match.txt"));

  // The default mode still type-checks with the same options.
  useDropzone({selectionMode: "replace"});
  useDropzone({});

  return null;
}

export const BatchQueueComponent = (
  <Dropzone selectionMode="batchQueue">
    {({batches, removeBatch, clearFiles}) => (
      <div>
        {batches.map(batch => (
          <section key={batch.batchId}>
            {batch.acceptedFiles.map(file => (
              <span key={file.name}>{file.name}</span>
            ))}
            {batch.fileRejections.map(({file, errors}) => (
              <span key={file.name}>{errors.map(error => error.message).join(",")}</span>
            ))}
            <button type="button" onClick={() => removeBatch(batch.batchId)}>
              Remove batch
            </button>
          </section>
        ))}
        <button type="button" onClick={clearFiles}>
          Reset
        </button>
      </div>
    )}
  </Dropzone>
);
