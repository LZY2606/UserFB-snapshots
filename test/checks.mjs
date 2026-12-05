// Application checks for the SEQUENCE spill engine.
//
// Each group drives the real Go engine through cmd/sheetcli's JSON line
// protocol. groups normal, counterexample and recovery mirror materials/cases.json
// and add edge cases for blocking, shrinking, moves, undo and recomputation.
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import {spawnSync, spawn} from "node:child_process";
import {createInterface} from "node:readline";

const repo = process.cwd();
const binDir = fs.mkdtempSync(path.join(os.tmpdir(), "sheetcli-"));
const binPath = path.join(binDir, "sheetcli");
const build = spawnSync("go", ["build", "-o", binPath, "./cmd/sheetcli"], {encoding: "utf8"});
if (build.status !== 0) {
  throw new Error(`failed to build sheetcli: ${build.stderr || build.error}`);
}

function startCli() {
  const proc = spawn(binPath, [], {stdio: ["pipe", "pipe", "inherit"]});
  const rl = createInterface({input: proc.stdout});
  const queue = [];
  const waiters = [];
  rl.on("line", (line) => {
    const value = JSON.parse(line);
    const waiter = waiters.shift();
    if (waiter) waiter.resolve(value); else queue.push(value);
  });
  proc.on("error", (err) => {
    while (waiters.length) waiters.shift().reject(err);
  });
  return {
    call(request) {
      proc.stdin.write(JSON.stringify(request) + "\n");
      return new Promise((resolve, reject) => {
        if (queue.length) resolve(queue.shift());
        else waiters.push({resolve, reject});
      });
    },
    close() {
      proc.stdin.end();
      proc.kill();
    },
  };
}

const textOf = (state, address) => {
  const cell = state.cells[address];
  return cell ? cell.text : "";
};
const kindOf = (state, address) => {
  const cell = state.cells[address];
  return cell ? cell.kind : "empty";
};
const parseAddr = (addr) => {
  const m = /^([A-Z]+)(\d+)$/.exec(addr);
  let col = 0;
  for (const ch of m[1]) col = col * 26 + ch.charCodeAt(0) - 64;
  return {row: Number(m[2]), col};
};
const addrOf = (row, col) => {
  let name = "";
  for (let n = col; n > 0; n = Math.floor((n - 1) / 26)) {
    name = String.fromCharCode(65 + (n - 1) % 26) + name;
  }
  return name + row;
};

// Collect every derived cell reported for a published array.
async function spillKeys(cli, source, state) {
  const array = state.arrays.find((a) => a.source === source);
  if (!array) return [];
  const pos = parseAddr(source);
  const out = [];
  for (let r = 0; r < array.rows; r++) {
    for (let c = 0; c < array.cols; c++) out.push(addrOf(pos.row + r, pos.col + c));
  }
  return out;
}

export const checks = [
  {
    name: "normal",
    async run(c) {
      const cli = startCli();
      try {
        // Sample case: A1=SEQ(2,2,1) with a handwritten B2=9.
        let res = await cli.call({cmd: "load", inputs: {B2: "9"}});
        c.ok(!res.error, "load blocked sample");
        res = await cli.call({cmd: "set", addr: "A1", text: "=SEQ(2,2,1)"});
        c.ok(res.outcome.ok, "array source is stored even when its rectangle is blocked");
        let state = res.state;
        c.equal(textOf(state, "A1"), "阻挡B2", "the blocking address is shown on the source");
        c.equal(kindOf(state, "A1"), "blocked", "source cell reports blocked kind");
        c.equal(kindOf(state, "A2"), "empty", "no residual array value at A2");
        c.equal(kindOf(state, "B1"), "empty", "no residual array value at B1");
        c.equal(textOf(state, "B2"), "9", "blocking handwritten value is preserved");
        c.equal(kindOf(state, "B2"), "value", "blocker remains an ordinary value");
        c.equal(state.arrays.filter((a) => a.state === "published").length, 0, "nothing is published");
        // The array is atomic: there must be no partial ownership ghosts.
        const strayResults = Object.values(state.cells).filter((v) => v.kind === "array-result");
        c.equal(strayResults.length, 0, "blocked array publishes no result cells");
        c.equal(await cli.call({cmd: "cell", addr: "A2"}).then((r) => r.cell.kind), "empty", "cell query agrees");

        // Freeing the blocker restores the whole rectangle automatically.
        await cli.call({cmd: "clear", addr: "B2"});
        res = await cli.call({cmd: "state"});
        state = res.state;
        for (let r = 0; r < 2; r++) {
          for (let col = 0; col < 2; col++) {
            const address = addrOf(1 + r, 1 + col);
            const value = String(1 + r * 2 + col);
            c.equal(textOf(state, address), value, `${address} spills row-major after unblocking`);
            c.equal(kindOf(state, address), address === "A1" ? "array" : "array-result", `${address} has the right role`);
          }
        }
        c.equal(kindOf(state, "B2"), "array-result", "the blocker became a result cell after clearing");
      } finally {
        cli.close();
      }
    },
  },
  {
    name: "counterexample",
    async run(c) {
      const cli = startCli();
      try {
        await cli.call({cmd: "load", inputs: {}});
        await cli.call({cmd: "set", addr: "A1", text: "=SEQ(2,2,1)"});
        await cli.call({cmd: "set", addr: "D1", text: "=B2+10"});
        let res = await cli.call({cmd: "state"});
        c.equal(textOf(res.state, "B2"), "4", "2x2 spill reaches B2");
        c.equal(textOf(res.state, "D1"), "14", "formula can reference a spill result cell");

        res = await cli.call({cmd: "set", addr: "A1", text: "=SEQ(1,1,7)"});
        const state = res.state;
        c.equal(textOf(state, "A1"), "7", "source keeps its new 1x1 value");
        c.equal(kindOf(state, "A1"), "array", "1x1 array still marks its source");
        for (const addr of ["B1", "A2", "B2"]) {
          c.equal(kindOf(state, addr), "empty", `${addr} is released when the array shrinks`);
          c.ok((state.cells[addr]?.text ?? "") === "", `${addr} has no stale text`);
        }
        const release = Object.values(state.cells).filter((v) => v.kind === "array-result");
        c.equal(release.length, 0, "shrinking leaves no ghost result cells");
        c.equal(textOf(state, "D1"), "10", "a reference to a released spill cell reads as 0");
        // Released cells are editable again.
        res = await cli.call({cmd: "set", addr: "B2", text: "5"});
        c.ok(res.outcome.ok, "released B2 accepts handwritten input");
        c.equal(textOf(res.state, "B2"), "5", "B2 now holds the handwritten 5");
        // The old spill must not reappear when the array grows again around B2.
        res = await cli.call({cmd: "set", addr: "A1", text: "=SEQ(2,2,1)"});
        c.equal(kindOf(res.state, "A1"), "blocked", "regrowing over a new value is blocked, not overwritten");
        c.equal(textOf(res.state, "A1"), "阻挡B2", "blocking address is precise");
        c.equal(textOf(res.state, "B2"), "5", "the handwritten value survives");
      } finally {
        cli.close();
      }
    },
  },
  {
    name: "recovery",
    async run(c) {
      const cli = startCli();
      try {
        await cli.call({cmd: "load", inputs: {}});
        const created = await cli.call({cmd: "set", addr: "A1", text: "=SEQ(2,2,1)"});
        const undoBefore = created.state.undo;
        let res = await cli.call({cmd: "set", addr: "B2", text: "5"});
        c.ok(!res.outcome.ok, "editing a result cell is rejected");
        c.equal(res.outcome.code, "result-cell", "rejection names the result-cell reason");
        c.equal(res.outcome.source, "A1", "rejection points at the array source");
        c.equal(res.outcome.cell.kind, "array", "the reported source cell is the array");
        c.equal(res.state.undo, undoBefore, "rejected edit adds no fake undo entry");
        c.equal(textOf(res.state, "B2"), "4", "the spill value is unchanged");
        const hist = await cli.call({cmd: "state"});
        c.equal(hist.state.undo, undoBefore, "state still reports the same undo depth");
        c.equal(hist.state.redo, 0, "no redo entry was created either");

        // Undo removes the array itself; a further undo has nothing else to do.
        res = await cli.call({cmd: "undo"});
        c.ok(res.outcome.ok, "undo succeeds after a rejected edit");
        c.equal(textOf(res.state, "A1"), "", "undo removed the array source");
        c.equal(Object.values(res.state.cells).filter((v) => v.kind === "array-result").length, 0, "undo released the spill");
        res = await cli.call({cmd: "undo"});
        c.ok(!res.outcome.ok, "a rejected edit left no extra undo step");
        c.equal(res.outcome.code, "nothing-to-undo", "second undo reports an empty stack");

        // A failed move must preserve the original rectangle and refs.
        await cli.call({cmd: "load", inputs: {}});
        await cli.call({cmd: "set", addr: "A1", text: "=SEQ(2,2,1)"});
        await cli.call({cmd: "set", addr: "D1", text: "=A2*2"});
        await cli.call({cmd: "set", addr: "F4", text: "77"});
        res = await cli.call({cmd: "move", from: "A1", to: "E3"});
        c.ok(!res.outcome.ok, "move onto an occupied target rectangle is rejected");
        c.equal(res.outcome.code, "blocked-target", "blocked target is reported");
        c.equal(textOf(res.state, "A1"), "1", "failed move leaves the source in place");
        c.equal(textOf(res.state, "D1"), "6", "failed move leaves the spill reference working");
        c.equal(textOf(res.state, "F4"), "77", "failed move does not touch the blocker");

        // A successful move carries the spill and releases old cells.
        res = await cli.call({cmd: "move", from: "A1", to: "C3"});
        c.ok(res.outcome.ok, "move into free space succeeds");
        c.equal(textOf(res.state, "C3"), "1", "source moved to C3");
        c.equal(textOf(res.state, "D4"), "4", "spill follows its source");
        c.equal(res.state.cells["D4"].source, "C3", "result ownership points at the new source");
        for (const addr of ["A1", "A2", "B1", "B2"]) {
          c.equal(kindOf(res.state, addr), "empty", `${addr} is released by the move`);
        }
        c.equal(textOf(res.state, "D1"), "0", "moved-away ref is absolute and now reads 0");
        c.equal(textOf(res.state, "F4"), "77", "unrelated value untouched");
        // Moving a result cell is refused with the source address.
        res = await cli.call({cmd: "move", from: "D4", to: "H9"});
        c.ok(!res.outcome.ok, "result cells cannot be moved");
        c.equal(res.outcome.source, "C3", "result-cell move points at source C3");
        c.equal(textOf(res.state, "D4"), "4", "refused move leaves the spill intact");

        // Undo/redo across several actions must not leave ghost ownership.
        const before = (await cli.call({cmd: "state"})).state;
        res = await cli.call({cmd: "undo"});
        c.ok(res.outcome.ok, "undo the move");
        c.equal(Object.values(res.state.cells).filter((v) => v.kind === "array-result").length, 3, "undo restores exactly three result cells");
        c.equal(res.state.undo, before.undo - 1, "undo depth decreases by exactly one");
        c.equal(res.state.redo, before.redo + 1, "redo depth increases by exactly one");
        // Every bump in derived ownership must be reflected by a fresh state;
        // no leftover array-result cells may point at the old source.
        const ghosts = Object.values(res.state.cells).filter(
          (v) => v.kind === "array-result" && v.source === "C3" && !["D3", "D4", "C4"].includes(v.address),
        );
        c.equal(ghosts.length, 0, "no ghost result cells remain after undo");
        res = await cli.call({cmd: "redo"});
        c.ok(res.outcome.ok, "redo the move");
        c.equal(kindOf(res.state, "A1"), "empty", "redo re-applies the move");
        c.equal(kindOf(res.state, "C3"), "array", "redo restores the array source");
        c.equal(Object.values(res.state.cells).filter((v) => v.kind === "array-result").length, 3, "redo publishes exactly three result cells");
        c.equal(res.state.arrays.length, 1, "exactly one array exists after redo");
        // A cycle reports #CYCLE and must not leave partial results behind.
        await cli.call({cmd: "load", inputs: {}});
        await cli.call({cmd: "set", addr: "A1", text: "=B1+1"});
        await cli.call({cmd: "set", addr: "B1", text: "=A1+1"});
        res = await cli.call({cmd: "state"});
        c.equal(textOf(res.state, "A1"), "#CYCLE", "cycle is reported in A1");
        c.equal(textOf(res.state, "B1"), "#CYCLE", "cycle is reported in B1");
        c.equal(Number.isInteger(res.state.cells["A1"].value), false, "no partial numeric result is published for a cycle");
        // Redo stack must be cleared by a new edit so history is coherent.
        await cli.call({cmd: "undo"});
        res = await cli.call({cmd: "set", addr: "B1", text: "4"});
        c.equal(res.state.redo, 0, "new edit clears the redo stack");
        c.equal(textOf(res.state, "A1"), "5", "dependency recomputes after breaking the cycle");
      // The engine must accept bare formulas too (the UI normally adds '=').
      res = await cli.call({cmd: "set", addr: "E2", text: "2*A1+1"});
      c.ok(res.outcome.ok, "bare A1 arithmetic is accepted as a formula");
      c.equal(textOf(res.state, "E2"), "11", "bare formula evaluates with precedence");
      // Spill references after shrink: a released cell reads 0, not stale data.
      await cli.call({cmd: "load", inputs: {A1: "=SEQ(2,3,1)", F1: "=A2+C2"}});
      res = await cli.call({cmd: "state"});
      c.equal(textOf(res.state, "F1"), "10", "formula can sum two spill cells");
      await cli.call({cmd: "set", addr: "A1", text: "=SEQ(1,1,5)"});
      res = await cli.call({cmd: "state"});
      c.equal(textOf(res.state, "F1"), "0", "both released spill references read 0");
      c.equal(res.state.arrays.length, 1, "shrink leaves exactly one array");
      } finally {
        cli.close();
      }
    },
  },
];
