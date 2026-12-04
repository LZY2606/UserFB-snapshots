/**
 * @license
 * Copyright 2024 Google LLC
 * SPDX-License-Identifier: Apache-2.0
 */

import type {Workspace} from '../workspace.js';

/* Representation of a variable. */
export interface IVariableModel<T extends IVariableState> {
  /* Returns the unique ID of this variable. */
  getId(): string;

  /* Returns the user-visible name of this variable. */
  getName(): string;

  /**
   * Returns the type of the variable like 'int' or 'string'.  Does not need to be
   * unique. This will default to '' which is a specific type.
   */
  getType(): string;

  /* Sets the user-visible name of this variable. */
  setName(name: string): this;

  /* Sets the type of this variable. */
  setType(type: string): this;

  getWorkspace(): Workspace;

  /**
   * Returns the ID of the block that declares this variable when it is a
   * block-scoped local (e.g. a `variables_let` declaration). Returns null for
   * workspace-global variables created through the unscoped variable APIs.
   */
  getScopeId(): string | null;

  /* Serializes this variable */
  save(): T;
}

export interface IVariableModelStatic<T extends IVariableState> {
  new (
    workspace: Workspace,
    name: string,
    type?: string,
    id?: string,
    scopeId?: string | null,
  ): IVariableModel<T>;

  /**
   * Creates a new IVariableModel corresponding to the given state on the
   * specified workspace. This method must be static in your implementation.
   */
  load(state: T, workspace: Workspace): IVariableModel<T>;
}

/**
 * Represents the state of a given variable.
 */
export interface IVariableState {
  name: string;
  id: string;
  type?: string;
  /**
   * The ID of the block that declares a block-scoped local variable. Absent
   * (or null) for workspace-global variables.
   */
  scopeId?: string | null;
}
