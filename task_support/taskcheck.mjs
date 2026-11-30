let count = 0;
let failed = false;
export function check(condition, message = 'content assertion failed') {
  count++;
  if (!condition) { failed = true; throw new Error(message); }
}
process.once('beforeExit', () => {
  if (!count || failed) { process.exitCode = 3; return; }
  console.log('TASK_ASSERTIONS_DONE checks=' + count);
});
