/**
 * Every structural problem in a tParts() tree is reported with this error: an unknown slot,
 * an unpaired tag, an invalid tag, a slot count outside its configured range, or an
 * interpolation/formatter value that is not a plain JSON value.
 *
 * The error always names the resource that was being parsed (`key`, `ns`, `lng`), the
 * position inside that resource's template (`position`, 0-based, for tags and placeholders),
 * and the nesting path that led there (`path`, the resolved keys of every layer, root first).
 * A translation is never silently replaced by a fallback translation to hide a structural
 * problem.
 */
export class PartTreeError extends Error {
  constructor(code, message, details = {}) {
    const where = [];
    if (details.key !== undefined) where.push(`key "${details.key}"`);
    if (details.ns !== undefined) where.push(`namespace "${details.ns}"`);
    if (details.lng !== undefined) where.push(`language "${details.lng}"`);
    if (details.position !== undefined) where.push(`position ${details.position}`);
    if (details.path?.length) where.push(`path ${details.path.join(' -> ')}`);
    super(where.length ? `${message} (${where.join(', ')})` : message);
    this.name = 'PartTreeError';
    this.code = code;
    this.key = details.key;
    this.ns = details.ns;
    this.lng = details.lng;
    this.position = details.position;
    this.path = details.path ? [...details.path] : [];
    this.slot = details.slot;
  }
}

export default PartTreeError;
