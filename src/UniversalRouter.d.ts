/**
 * Universal Router (https://www.kriasoft.com/universal-router/)
 *
 * Copyright (c) 2015-present Kriasoft.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE.txt file in the root directory of this source tree.
 */

import pathToRegexp = require('path-to-regexp')

export interface QueryParams {
  [paramName: string]: string | string[]
}

export interface Context {
  [propName: string]: any
}

export interface ResolveContext extends Context {
  pathname: string
}

export interface RouteContext<C extends Context, R = any> extends ResolveContext {
  router: UniversalRouter<C, R>
  route: Route<C, R>
  baseUrl: string
  path: string
  params: QueryParams
  keys: pathToRegexp.Key[]
  next: (resume?: boolean) => Promise<R>
}

export interface LoadContext<C extends Context = Context> extends ResolveContext {
  router: UniversalRouter<C>
  route: Route<C>
  baseUrl: string
  path: string
  params: QueryParams
  keys: pathToRegexp.Key[]
  /** Data returned by the completed ancestor layers, outer-to-inner. */
  data: any[]
}

export interface LoadMatch<C extends Context = Context> {
  /** The original route object from the declared (or lazily returned) tree. */
  route: Route<C>
  /** Merged params from the root through this layer. */
  params: QueryParams
  /** This layer's `load` return value (undefined when no load was declared). */
  data: any
}

export interface LoadResult {
  /** Normalized destination pathname after any redirects. */
  pathname: string
  /** Winning branch, outer-to-inner; excludes the constructor virtual root. */
  matches: LoadMatch[]
}

export interface RedirectMarker {
  readonly [redirectBrand]: true
  to: string
}

export declare const redirectBrand: unique symbol

/** Create a marker returned by a route `load` to redirect the navigation. */
export declare function redirect(to: string): RedirectMarker

export type Result<T> = T | Promise<T | void> | void

export type Routes<C extends Context = Context, R = any> = Array<Route<C, R>>

export type ChildrenFactory<C extends Context = Context> = (
  context: LoadContext<C> & C,
  params: QueryParams,
) => Routes<C> | Promise<Routes<C>>

export interface Route<C extends Context = any, R = any> {
  path?: string | RegExp | Array<string | RegExp>
  name?: string
  parent?: Route<C, R> | null
  children?: Routes<C, R> | ChildrenFactory<C> | null
  action?: (context: RouteContext<C, R> & C, params: QueryParams) => Result<R>
  load?: (context: LoadContext<C> & C, params: QueryParams) => any | Promise<any>
}

export type ResolveRoute<C extends Context = Context, R = any> = (
  context: C & RouteContext<C, R>,
  params: QueryParams,
) => Result<R>

export type ErrorHandler<C extends Context = Context, R = any> = (
  error: Error & { status?: number },
  context: C & RouteContext<C, R>,
) => Result<R>

export interface Options<C extends Context = Context, R = any> {
  context?: C
  baseUrl?: string
  resolveRoute?: ResolveRoute<C, R>
  errorHandler?: ErrorHandler<C, R>
}

export default class UniversalRouter<C extends Context = Context, R = any> {
  static pathToRegexp: typeof pathToRegexp
  static redirect: typeof redirect
  baseUrl: string
  errorHandler?: ErrorHandler<C, R>
  resolveRoute: ResolveRoute<C, R>
  context: C & { router: UniversalRouter<C, R> }
  root: Route<C, R>
  /** True when the constructor wrapped an array of routes in a virtual root. */
  virtualRoot: boolean
  routesByName?: Map<string, Route<C, R>>
  constructor(routes: Route<C, R> | Routes<C, R>, options?: Options<C, R>)
  resolve(pathnameOrContext: string | ResolveContext): Promise<R>
  /** Load page data for a pathname without running route actions. */
  load(pathnameOrContext: string | ResolveContext): Promise<LoadResult>
}
