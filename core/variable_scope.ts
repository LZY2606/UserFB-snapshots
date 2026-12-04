/**
 * @license
 * Copyright 2025 Google LLC
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * Scope resolution for block-scoped local variables declared by the
 * `variables_let` block.
 *
 * Binding is always by variable ID: every reference field stores the ID of the
 * model it was explicitly bound to.  Visibility, however, is computed from the
 * real connection graph: a local is visible only inside the statement subtree
 * reached through the declaring block's `DO` input connection.  The
 * declaration's own `VALUE` input and its `NEXT` chain are deliberately not
 * part of the local's scope.
 *
 * This module has no runtime imports from the variable/field modules so that
 * it can be shared by the workspace event hook, the variable dropdown field
 * and the JavaScript generator without introducing import cycles.
 */

import type {Block} from './block.js';
import type {
  IVariableModel,
  IVariableState,
} from './interfaces/i_variable_model.js';
import {Msg} from './msg.js';
import type {Workspace} from './workspace.js';

/** Error code attached to Errors thrown when generating code for an out-of-scope local reference. */
export const LOCAL_OUT_OF_SCOPE_CODE = 'BLOCKLY_LOCAL_OUT_OF_SCOPE';

/** Warning icon message ID used for local-scope warnings (allows coexistence with other warnings). */
export const SCOPE_WARNING_ID = 'local_variable_scope';

/**
 * The block types whose `VAR` field is a variable reference governed by the
 * scope rules.  These are the standard getter, setter and change blocks.
 */
export const SCOPE_REFERENCE_TYPES: ReadonlySet<string> = new Set([
  'variables_get',
  'variables_set',
  'math_change',
]);

/** A single currently-unavailable local reference. */
export interface ScopeError {
  /** The ID of the reference block (variables_get / variables_set / math_change). */
  blockId: string;
  /** The variable ID the reference is explicitly bound to. */
  variableId: string;
  /** The ID of the declaring `variables_let` block recorded on the model. */
  scopeId: string;
}

/**
 * Returns the scope ID recorded on a variable model, or null for globals and
 * for models from older/custom implementations that do not provide it.
 */
export function getModelScopeId(
  variable: IVariableModel<IVariableState> | null | undefined,
): string | null {
  if (!variable) return null;
  const getScopeId = (variable as {getScopeId?: () => string | null})
    .getScopeId;
  return typeof getScopeId === 'function' ? getScopeId.call(variable) : null;
}

/**
 * @returns True if the given block is one of the standard variable reference
 *     blocks whose `VAR` field participates in scope resolution.
 */
export function isScopeReferenceBlock(block: Block | null | undefined): boolean {
  return !!block && SCOPE_REFERENCE_TYPES.has(block.type);
}

/**
 * Determine whether `referenceBlock` is lexically inside the `DO` statement
 * subtree of `declarationBlock`, following the actual connected edges.
 *
 * The walk starts at the reference block and moves through the connection that
 * points toward its parent (the output connection for value blocks, the
 * previous connection for statement blocks).  The first time the parent is the
 * declaration block, the entering connection must be the `DO` input
 * connection.  Entering through `VALUE`, `NEXT` or any other edge does not
 * count.  Intermediate statement chains (e.g. blocks chained through `next`)
 * are traversed edge by edge, so nested declarations are handled correctly.
 *
 * @param referenceBlock The block carrying the variable reference.
 * @param declarationBlock The `variables_let` block owning the local.
 * @returns True if the reference is reached through the declaration's DO edge.
 */
export function isWithinDoScope(
  referenceBlock: Block,
  declarationBlock: Block,
): boolean {
  let current: Block | null = referenceBlock;
  // The graph is a tree; the guard is just defensive against malformed cycles.
  let steps = 0;
  while (current && steps++ < 100000) {
    const upwardConnection =
      current.outputConnection?.targetConnection ??
      current.previousConnection?.targetConnection ??
      null;
    if (!upwardConnection) {
      return false;
    }
    const parentBlock = upwardConnection.getSourceBlock();
    if (!parentBlock) {
      return false;
    }
    if (parentBlock === declarationBlock) {
      const doInput = declarationBlock.getInput('DO');
      return !!doInput && doInput.connection === upwardConnection;
    }
    current = parentBlock;
  }
  return false;
}

/**
 * Returns the variable models visible from the given block: every
 * workspace-global model plus every block-scoped local whose declaring
 * `variables_let` block exists and whose `DO` subtree contains the block.
 *
 * The block's own currently-selected model is not added here; callers that
 * build a dropdown should additionally preserve the current selection so a
 * dangling reference still shows its original binding.
 *
 * @param block The block whose variable field is opening its dropdown.
 * @returns The visible variable models, in map order (callers may sort).
 */
export function getVisibleVariablesForBlock(
  block: Block,
): IVariableModel<IVariableState>[] {
  const workspace = block.workspace;
  const visible: IVariableModel<IVariableState>[] = [];
  for (const variable of workspace.getVariableMap().getAllVariables()) {
    const scopeId = getModelScopeId(variable);
    if (scopeId === null) {
      // Unscoped globals are visible everywhere.
      visible.push(variable);
      continue;
    }
    const declaration = workspace.getBlockById(scopeId);
    if (
      declaration &&
      declaration.type === 'variables_let' &&
      isWithinDoScope(block, declaration)
    ) {
      visible.push(variable);
    }
  }
  return visible;
}

/** Structural view of a FieldVariable's model handle. */
interface VariableFieldLike {
  referencesVariables?: () => boolean;
  getVariable?: () => IVariableModel<IVariableState> | null;
}

/**
 * Gets the variable model currently bound to a scope reference block's VAR
 * field.  Falls back to a map lookup by the field value for fields whose model
 * handle was not retained.
 */
function getReferenceVariable(
  block: Block,
): IVariableModel<IVariableState> | null {
  const field = block.getField('VAR') as VariableFieldLike | null;
  if (field && typeof field.getVariable === 'function') {
    const model = field.getVariable();
    if (model) return model;
  }
  const rawId = block.getFieldValue('VAR');
  if (typeof rawId === 'string' && rawId) {
    return block.workspace.getVariableMap().getVariableById(rawId);
  }
  return null;
}

/**
 * Find all currently-unavailable block-scoped local references in the
 * workspace.
 *
 * A local reference is unavailable when its declared `variables_let` block is
 * missing (declaration deleted) or when the reference is not connected into
 * that declaration's `DO` subtree (e.g. dragged out, or attached through
 * VALUE/NEXT).  Global references are never reported.
 *
 * The result entries always identify the actual reference block and the
 * original declaration identity recorded on the bound model; bindings are
 * never recomputed by name.
 *
 * @param workspace The workspace to inspect.
 * @returns Array of `{blockId, variableId, scopeId}` entries (order unspecified).
 */
export function getScopeErrors(workspace: Workspace): ScopeError[] {
  const errors: ScopeError[] = [];
  const blocks = workspace.getAllBlocks(false);
  for (const block of blocks) {
    if (!isScopeReferenceBlock(block)) continue;
    const field = block.getField('VAR');
    if (field && typeof field.referencesVariables === 'function' &&
      !field.referencesVariables()) {
      continue;
    }
    const variable = getReferenceVariable(block);
    if (!variable) continue;
    const scopeId = getModelScopeId(variable);
    if (scopeId === null) continue; // Global variable: always valid.
    const declaration = workspace.getBlockById(scopeId);
    const inScope =
      !!declaration &&
      declaration.type === 'variables_let' &&
      isWithinDoScope(block, declaration);
    if (!inScope) {
      errors.push({
        blockId: block.id,
        variableId: variable.getId(),
        scopeId,
      });
    }
  }
  return errors;
}

/**
 * Recompute the local-scope warning on every standard variable reference
 * block so rendered warnings agree with {@link getScopeErrors}.  Blocks that
 * are currently unavailable receive the scope warning (under a stable warning
 * ID); all other reference blocks have that warning removed.
 *
 * This does not fire events and is safe to call after every event batch.
 *
 * @param workspace The workspace whose warnings should be refreshed.
 * @returns The scope errors that were applied as warnings.
 */
export function refreshScopeWarnings(workspace: Workspace): ScopeError[] {
  const errors = getScopeErrors(workspace);
  const errorByBlock = new Map<string, ScopeError>();
  for (const error of errors) {
    errorByBlock.set(error.blockId, error);
  }
  const warningText =
    Msg['VARIABLES_LOCAL_OUT_OF_SCOPE'] ||
    'This local variable is only available inside the DO block of its ' +
      'declaration.';
  for (const block of workspace.getAllBlocks(false)) {
    if (!isScopeReferenceBlock(block)) continue;
    const error = errorByBlock.get(block.id);
    block.setWarningText(error ? warningText : null, SCOPE_WARNING_ID);
  }
  return errors;
}

/**
 * Builds a human-distinguishable menu label for a variable in a dropdown that
 * may contain several models sharing a name (global plus nested/parallel
 * locals).  When names collide (case-insensitive, matching Blockly's name
 * comparison), the scope origin is appended; otherwise the plain name is
 * returned.
 *
 * @param variable The model to label.
 * @param collidingNames The set of lower-cased names that occur more than once
 *     among the options in this menu.
 * @returns The menu label text.
 */
export function getScopeMenuLabel(
  variable: IVariableModel<IVariableState>,
  collidingNames: ReadonlySet<string>,
): string {
  const name = variable.getName();
  if (!collidingNames.has(name.toLowerCase())) {
    return name;
  }
  const scopeId = getModelScopeId(variable);
  if (scopeId === null) {
    return `${name} (global)`;
  }
  // The block ID is the stable identity of the declaration; a short prefix is
  // enough to tell parallel/nested declarations with the same name apart.
  return `${name} (local ${scopeId.slice(0, 8)})`;
}
