export async function runContract(fn, Sortable, groups) {
  if (typeof fn !== 'function') throw Error('default async check function is required');
  const counts = Object.fromEntries(groups.map(name => [name, 0]));
  const assert = (condition, message = 'assertion failed') => {if (!condition) throw Error(message);};
  const check = (group, condition) => {assert(group in counts, 'unknown group'); assert(condition, group + ' failed'); counts[group]++;};
  await fn({Sortable, assert, check});
  for (const [name, count] of Object.entries(counts)) assert(count > 0, 'empty check group: ' + name);
  return counts;
}
