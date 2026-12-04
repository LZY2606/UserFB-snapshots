/**
 * @license
 * Copyright 2012 Google LLC
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file Generating JavaScript for variable blocks, including the
 * block-scoped `variables_let` declaration.
 */

// Former goog.module ID: Blockly.JavaScript.variables

import type {Block} from '../../core/block.js';
import type {
  IVariableModel,
  IVariableState,
} from '../../core/interfaces/i_variable_model.js';
import type {JavascriptGenerator} from './javascript_generator.js';
import {Order} from './javascript_generator.js';

export function variables_get(
  block: Block,
  generator: JavascriptGenerator,
): [string, Order] {
  // Variable getter. The VAR field stores the bound variable ID; the
  // generator resolves it through the same scope-aware ID map as the editor.
  const code = generator.getVariableIdName(block.getFieldValue('VAR') as string);
  return [code, Order.ATOMIC];
}

export function variables_set(block: Block, generator: JavascriptGenerator) {
  // Variable setter.
  const argument0 =
    generator.valueToCode(block, 'VALUE', Order.ASSIGNMENT) || '0';
  const varName = generator.getVariableIdName(
    block.getFieldValue('VAR') as string,
  );
  return varName + ' = ' + argument0 + ';\n';
}

/**
 * Generator for `variables_let`.
 *
 * Emits a block-scoped `let` declaration wrapped in a plain block so the
 * binding is visible only to the generated DO body.  The VALUE initializer is
 * generated once (defaulting to `0` when unconnected) and is evaluated in the
 * outer scope because it is part of the declaration line.  The DO body is
 * emitted inside the wrapper; the block's NEXT chain is appended by the
 * generator's scrub step after this code and therefore lies outside the local
 * scope.  Each local model has a distinct generated identifier, so nested or
 * parallel declarations sharing a name cannot capture each other.
 */
export function variables_let(
  block: Block,
  generator: JavascriptGenerator,
): string {
  // VALUE is evaluated exactly once as the initializer; an empty input is 0.
  const valueCode =
    generator.valueToCode(block, 'VALUE', Order.ASSIGNMENT) || '0';

  // Prefer the declaration block's owned model (stable ID); fall back to the
  // VAR field value for blocks restored through other paths.
  const letBlock = block as Block & {
    getLetVariable?: () => IVariableModel<IVariableState>;
  };
  const declaredVariable =
    typeof letBlock.getLetVariable === 'function'
      ? letBlock.getLetVariable()
      : null;
  const variableId = declaredVariable
    ? declaredVariable.getId()
    : (block.getFieldValue('VAR') as string);
  const varName = generator.getVariableIdName(variableId);

  // statementToCode indents the DO body by one generator indent.
  const doCode = generator.statementToCode(block, 'DO');

  return (
    '{\n' +
    generator.INDENT +
    'let ' +
    varName +
    ' = ' +
    valueCode +
    ';\n' +
    doCode +
    '}\n'
  );
}
