/**
 * @license
 * Copyright 2012 Google LLC
 * SPDX-License-Identifier: Apache-2.0
 */

// Former goog.module ID: Blockly.libraryBlocks.variables

import type {Block} from '../core/block.js';
import {
  createBlockDefinitionsFromJsonArray,
  defineBlocks,
} from '../core/common.js';
import * as ContextMenu from '../core/contextmenu.js';
import type {
  ContextMenuOption,
  LegacyContextMenuOption,
} from '../core/contextmenu_registry.js';
import * as Extensions from '../core/extensions.js';
import '../core/field_label.js';
import {FieldTextInput} from '../core/field_textinput.js';
import type {FieldVariable} from '../core/field_variable.js';
import type {
  IVariableModel,
  IVariableState,
} from '../core/interfaces/i_variable_model.js';
import {Msg} from '../core/msg.js';
import * as Variables from '../core/variables.js';

/**
 * A dictionary of the block definitions provided by this module.
 */
export const blocks = createBlockDefinitionsFromJsonArray([
  // Block for variable getter.
  {
    'type': 'variables_get',
    'message0': '%1',
    'args0': [
      {
        'type': 'field_variable',
        'name': 'VAR',
        'variable': '%{BKY_VARIABLES_DEFAULT_NAME}',
      },
    ],
    'output': null,
    'style': 'variable_blocks',
    'helpUrl': '%{BKY_VARIABLES_GET_HELPURL}',
    'tooltip': '%{BKY_VARIABLES_GET_TOOLTIP}',
    'extensions': ['contextMenu_variableSetterGetter'],
  },
  // Block for variable setter.
  {
    'type': 'variables_set',
    'message0': '%{BKY_VARIABLES_SET}',
    'args0': [
      {
        'type': 'field_variable',
        'name': 'VAR',
        'variable': '%{BKY_VARIABLES_DEFAULT_NAME}',
      },
      {
        'type': 'input_value',
        'name': 'VALUE',
        'ariaLabelText': '%{BKY_INPUT_LABEL_VARIABLES_SET}',
      },
    ],
    'previousStatement': null,
    'nextStatement': null,
    'style': 'variable_blocks',
    'tooltip': '%{BKY_VARIABLES_SET_TOOLTIP}',
    'helpUrl': '%{BKY_VARIABLES_SET_HELPURL}',
    'extensions': ['contextMenu_variableSetterGetter'],
  },
]);

/** Type of a block that has CUSTOM_CONTEXT_MENU_VARIABLE_GETTER_SETTER_MIXIN */
type VariableBlock = Block & VariableMixin;
interface VariableMixin extends VariableMixinType {}
type VariableMixinType =
  typeof CUSTOM_CONTEXT_MENU_VARIABLE_GETTER_SETTER_MIXIN;

/**
 * Mixin to add context menu items to create getter/setter blocks for this
 * setter/getter.
 * Used by blocks 'variables_set' and 'variables_get'.
 */
const CUSTOM_CONTEXT_MENU_VARIABLE_GETTER_SETTER_MIXIN = {
  /**
   * Add menu option to create getter/setter block for this setter/getter.
   *
   * @param options List of menu options to add to.
   */
  customContextMenu: function (
    this: VariableBlock,
    options: Array<ContextMenuOption | LegacyContextMenuOption>,
  ) {
    if (!this.isInFlyout) {
      let oppositeType;
      let contextMenuMsg;
      // Getter blocks have the option to create a setter block, and vice versa.
      if (this.type === 'variables_get') {
        oppositeType = 'variables_set';
        contextMenuMsg = Msg['VARIABLES_GET_CREATE_SET'];
      } else {
        oppositeType = 'variables_get';
        contextMenuMsg = Msg['VARIABLES_SET_CREATE_GET'];
      }

      const varField = this.getField('VAR')!;
      const newVarBlockState = {
        type: oppositeType,
        fields: {VAR: varField.saveState(true)},
      };

      options.push({
        enabled: this.workspace.remainingCapacity() > 0,
        text: contextMenuMsg.replace('%1', varField.getText()),
        callback: ContextMenu.callbackFactory(this, newVarBlockState),
      });
      // Getter blocks have the option to rename or delete that variable.
    } else {
      if (
        this.type === 'variables_get' ||
        this.type === 'variables_get_reporter'
      ) {
        const name = this.getField('VAR')!.getText();
        const renameOption = {
          text: Msg['RENAME_VARIABLE'].replace('%1', name),
          enabled: true,
          callback: renameOptionCallbackFactory(this),
        };
        const deleteOption = {
          text: Msg['DELETE_VARIABLE'].replace('%1', name),
          enabled: true,
          callback: deleteOptionCallbackFactory(this),
        };
        options.unshift(renameOption);
        options.unshift(deleteOption);
      }
    }
  },
};

/**
 * Factory for callbacks for rename variable dropdown menu option
 * associated with a variable getter block.
 *
 * @param block The block with the variable to rename.
 * @returns A function that renames the variable.
 */
const renameOptionCallbackFactory = function (
  block: VariableBlock,
): () => void {
  return function () {
    const workspace = block.workspace;
    const variableField = block.getField('VAR') as FieldVariable;
    const variable = variableField.getVariable()!;
    Variables.renameVariable(workspace, variable);
  };
};

/**
 * Factory for callbacks for delete variable dropdown menu option
 * associated with a variable getter block.
 *
 * @param block The block with the variable to delete.
 * @returns A function that deletes the variable.
 */
const deleteOptionCallbackFactory = function (
  block: VariableBlock,
): () => void {
  return function () {
    const variableField = block.getField('VAR') as FieldVariable;
    const variable = variableField.getVariable();
    if (variable) {
      Variables.deleteVariable(variable.getWorkspace(), variable, block);
    }
  };
};

Extensions.registerMixin(
  'contextMenu_variableSetterGetter',
  CUSTOM_CONTEXT_MENU_VARIABLE_GETTER_SETTER_MIXIN,
);

// Register provided blocks.
defineBlocks(blocks);

// ---------------------------------------------------------------------------
// variables_let: a block-scoped local variable declaration.
//
// The VAR field is an editable *name* (a text input), not a variable
// dropdown.  The block owns exactly one VariableModel with its own stable ID
// and getScopeId() === this block's ID.  Editing VAR renames that model only;
// the ID (and therefore every explicit reference binding) is preserved.
// Visibility is resolved by the connection graph (see core/variable_scope.ts):
// the local is visible inside the DO statement subtree only.
// ---------------------------------------------------------------------------

/** Default declaration name used when a new variables_let block is created. */
const VARIABLES_LET_DEFAULT_NAME = 'x';

/** Key used in the block's extra state to persist the owned variable ID. */
const VARIABLES_LET_VARIABLE_ID_KEY = 'variableId';

/** Structural type of a variables_let block instance. */
interface VariablesLetBlock extends Block {
  localVariable_?: IVariableModel<IVariableState>;
  getLetVariable(): IVariableModel<IVariableState>;
  syncLetVariableName(newName: string): void;
}

/**
 * Text field for the declaration name.  Every committed value is pushed back to
 * the owning block's variable model so the model name and all reference labels
 * stay in sync while the variable ID never changes.
 */
class FieldLetName extends FieldTextInput {
  protected override doValueUpdate_(newValue: string) {
    super.doValueUpdate_(newValue);
    const block = this.getSourceBlock() as VariablesLetBlock | null;
    if (block && typeof block.syncLetVariableName === 'function') {
      block.syncLetVariableName(String(newValue));
    }
  }
}

/** Normalizes a declaration name, falling back to the default for empty input. */
function normalizeLetName(value: unknown): string {
  const name = String(value == null ? '' : value)
    .replace(/[\s ]+/g, ' ')
    .trim();
  return name || VARIABLES_LET_DEFAULT_NAME;
}

/**
 * The `variables_let` block definition.  Registered as a custom definition (not
 * pure JSON) so it can own and persist its local variable model.
 */
const variablesLetDefinition = {
  /** Builds the inputs/fields and the (lazily-created) owned model. */
  init(this: VariablesLetBlock) {
    this.setStyle('variable_blocks');

    const nameField = new FieldLetName(VARIABLES_LET_DEFAULT_NAME, (value) =>
      normalizeLetName(value),
    );

    // First row: "let <VAR> = <VALUE>".  The VALUE input is evaluated in the
    // enclosing (outer) scope, never in the local's own scope.
    const valueInput = this.appendValueInput('VALUE');
    valueInput.appendField(Msg['VARIABLES_LET_KEYWORD'] || 'let');
    valueInput.appendField(nameField, 'VAR');
    valueInput.appendField(Msg['VARIABLES_LET_EQUALS'] || '=');

    // Second row: the DO statement slot.  Statements connected here (and their
    // descendants) are the only places where the local is visible.
    this.appendStatementInput('DO').appendField(
      Msg['VARIABLES_LET_DO'] || 'do',
    );

    // The declaration itself chains in both directions; the NEXT chain is
    // outside the local's scope.
    this.setPreviousStatement(true, null);
    this.setNextStatement(true, null);

    this.setTooltip(
      Msg['VARIABLES_LET_TOOLTIP'] ||
        'Declares a local variable visible only inside the DO block.',
    );
    this.setHelpUrl(Msg['VARIABLES_LET_HELPURL'] || '');
  },

  /**
   * Returns the model owned by this declaration, creating it on first access.
   * The model carries this block's ID as its scope ID and a fresh unique
   * variable ID.
   */
  getLetVariable(this: VariablesLetBlock): IVariableModel<IVariableState> {
    if (!this.localVariable_) {
      const fieldText = this.getFieldValue('VAR');
      const name = normalizeLetName(
        typeof fieldText === 'string'
          ? fieldText
          : VARIABLES_LET_DEFAULT_NAME,
      );
      this.localVariable_ = this.workspace
        .getVariableMap()
        .createScopedVariable(name, this.id);
    }
    return this.localVariable_;
  },

  /**
   * Updates the owned model's name after the VAR text field changes and
   * refreshes every variable field bound to the same ID.  No ID is ever
   * changed and no same-named model is merged.
   */
  syncLetVariableName(this: VariablesLetBlock, newName: string) {
    const name = normalizeLetName(newName);
    const variable = this.getLetVariable();
    if (variable.getName() === name) return;
    variable.setName(name);
    for (const block of this.workspace.getAllBlocks(false)) {
      block.updateVarName(variable);
    }
  },

  /** The declaration block exposes exactly its own declared model. */
  getVarModels(this: VariablesLetBlock): IVariableModel<IVariableState>[] {
    return [this.getLetVariable()];
  },

  /** Persist the owned variable ID alongside the block JSON. */
  saveExtraState(this: VariablesLetBlock) {
    return {
      [VARIABLES_LET_VARIABLE_ID_KEY]: this.getLetVariable().getId(),
    };
  },

  /**
   * Restore the owned model by its persisted ID (or by the scope tag when the
   * workspace variables were loaded first).  When neither exists, recreate a
   * scoped model with the persisted ID so undo/redo and JSON round-trips keep
   * the original variable ID.
   */
  loadExtraState(this: VariablesLetBlock, state: AnyDuringMigration) {
    const preferredId =
      state && typeof state === 'object'
        ? state[VARIABLES_LET_VARIABLE_ID_KEY]
        : null;
    const map = this.workspace.getVariableMap();
    let variable: IVariableModel<IVariableState> | null =
      preferredId != null ? map.getVariableById(String(preferredId)) : null;
    if (!variable) {
      variable =
        map
          .getAllVariables()
          .find((candidate) => candidate.getScopeId() === this.id) ?? null;
    }
    if (!variable) {
      const fieldText = this.getFieldValue('VAR');
      const name = normalizeLetName(
        typeof fieldText === 'string'
          ? fieldText
          : VARIABLES_LET_DEFAULT_NAME,
      );
      variable = map.createScopedVariable(
        name,
        this.id,
        preferredId != null ? String(preferredId) : undefined,
      );
    }
    this.localVariable_ = variable;
  },
};

defineBlocks({
  'variables_let': variablesLetDefinition as unknown as BlockDefinition,
});
