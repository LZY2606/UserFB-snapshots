/**
 * Plugin: "virtual_scroll" (Tom Select)
 * Copyright (c) contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may not use this
 * file except in compliance with the License. You may obtain a copy of the License at:
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software distributed under
 * the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF
 * ANY KIND, either express or implied. See the License for the specific language
 * governing permissions and limitations under the License.
 *
 */

import type TomSelect from '../../tom-select.ts';
import { TomOption } from '../../types/index.ts';
import { addClasses, removeClasses, parentMatch } from '../../vanilla.ts';

/**
 * Pagination state kept independently for every query string.
 *
 * The cursor returned by getUrl() is only *reserved* by the request that is
 * about to be issued. It becomes the committed cursor for the next page only
 * when that page is confirmed through the load callback. When the request fails
 * (or is cancelled/superseded), the reservation is rolled back to the committed
 * cursor, so retrying requests exactly the same page/cursor.
 *
 * Because the state is keyed by query, switching ab -> abc -> ab preserves each
 * query's confirmed pages and next cursor; a late callback for one query only
 * touches that query's state and never the menu currently displayed.
 */
interface VirtualScrollQueryState {
	query				: string;
	/** Cursor for the next page that has been committed by a confirmed page. */
	cursor				: any;
	/** Whether `cursor` holds a usable (truthy) next-page cursor. */
	hasCursor			: boolean;
	/** Cursor reserved by the request currently in flight. */
	takenCursor			: any;
	inFlight			: boolean;
	/** Monotonic request token; each dispatched request gets the current seq. */
	seq					: number;
	/** At least one page of this query has been confirmed and cached. */
	loaded				: boolean;
	/** The pagination API (getUrl/setNextUrl) has been used for this query. */
	paginated			: boolean;
	/** Confirmed pages in return order (raw option arrays), used to restore the query. */
	pages				: TomOption[][];
	/** setNextUrl() was called during the current request. */
	nextProvided		: boolean;
	/** The latest request for this query failed and its cursor is retryable. */
	failed				: boolean;
}

interface PageRequest {
	query				: string;
	seq					: number;
	/** True when the request fetches a page after the query's first confirmed page. */
	isMore				: boolean;
	/** Committed cursor snapshot taken before the request (rollback on failure). */
	committedCursor		: any;
	committedHasNext	: boolean;
	settled				: boolean;
}

export default function(this:TomSelect) {
	const self							= this;
	const orig_canLoad					= self.canLoad;
	const orig_clearActiveOption		= self.clearActiveOption;
	const orig_loadCallback				= self.loadCallback;
	const orig_load						= self.load;

	var states:{[key:string]:VirtualScrollQueryState}	= {};
	var dropdown_content:HTMLElement;
	var load_more_opt:HTMLElement|null	= null;
	var default_values: string[]		= [];
	var default_values_loaded			= false;
	var default_pagination:any;
	var default_options: TomOption[]	= [];
	var html_values: string[]			= [];
	var preload_requested				= false;
	var destroyed						= false;

	// Query whose confirmed pages currently back the option store. The refreshOptions
	// hook uses this to decide whether a cached query must be re-merged after a switch.
	var store_query						= '';

	// Mode of the load() currently being dispatched. loadMoreIfNeeded() and
	// retryLoad() set this before calling self.load(); a search/preload load
	// leaves it as 'first'. It is read by the hooked canLoad() while orig_load
	// runs and reset in the load hook's finally block.
	var dispatch_mode:'first'|'more'|'retry'	= 'first';

	// True only while a subsequent page's callback is being applied, so the
	// hooked clearActiveOption() can keep the active option/scroll position.
	var applying_more					= false;


	if( !self.settings.shouldLoadMore ){

		// return true if additional results should be loaded
		self.settings.shouldLoadMore = ():boolean=>{

			const scroll_percent = dropdown_content.clientHeight / (dropdown_content.scrollHeight - dropdown_content.scrollTop);
			if( scroll_percent > 0.9 ){
				return true;
			}

			if( self.activeOption ){
				var selectable	= self.selectable();
				var index		= Array.from(selectable).indexOf(self.activeOption);
				if( index >= (selectable.length-2) ){
					return true;
				}
			}

			return false;
		}
	}


	if( !self.settings.firstUrl ){
		throw 'virtual_scroll plugin requires a firstUrl() method';
	}


	// in order for virtual scrolling to work,
	// options need to be ordered the same way they're returned from the remote data source
	self.settings.sortField			= [{field:'$order'},{field:'$score'}];


	const getState = (query:string):VirtualScrollQueryState => {

		var st = states[query];
		if( !st ){
			st = {
				query,
				cursor				: undefined,
				hasCursor			: false,
				takenCursor			: undefined,
				inFlight			: false,
				seq					: 0,
				loaded				: false,
				paginated			: false,
				pages				: [],
				nextProvided		: false,
				failed				: false,
			};
			states[query] = st;
		}
		return st;
	};


	// can we load more results for given query?
	//
	// The server cursor supplied through firstUrl()/setNextUrl() is the only
	// signal that another page exists. maxOptions only bounds how many options
	// refreshOptions() renders; reaching that display cap must never be mistaken
	// for the server running out of pages.
	const canLoadMore = (query:string):boolean => {

		const st = states[query];
		if( !st || !st.paginated || st.inFlight ){
			return false;
		}

		return st.hasCursor && !!st.cursor;
	};


	const clearFilter = (option:TomOption, value:string):boolean => {
		if( self.items.indexOf(value) >= 0 || default_values.indexOf(value) >= 0 ){
			return true;
		}
		return false;
	};


	// set the next url that will be loaded for `value` after the current page is confirmed
	self.setNextUrl = (value:string,next_url:any):void => {
		const st = getState(value);
		st.cursor			= next_url;
		st.nextProvided		= true;
	};

	// getUrl() to be used in settings.load(). Returns the cursor for the page
	// the loader is about to fetch and reserves it. The committed cursor is not
	// advanced here: a failed/cancelled request rolls the reservation back so
	// the same cursor can be retried.
	self.getUrl = (query:string):any =>{

		const st = getState(query);
		st.paginated	= true;
		st.nextProvided	= false;

		if( st.hasCursor ){
			// Continuation (or a retry after rollback): fetch the committed cursor.
			st.takenCursor = st.cursor;
			return st.cursor;
		}

		// First page for this query: obtain the initial cursor from firstUrl().
		const url = self.settings.firstUrl.call(self,query);
		st.cursor			= url;
		st.hasCursor		= true;
		st.takenCursor		= url;
		return url;
	};

	// clear pagination state for every query
	self.clearPagination = ():void =>{
		states = {};
	};

	// Re-run the page whose cursor was reserved by the last failed/cancelled
	// request for `query` (defaults to the query currently in the input). Returns
	// false when there is nothing retryable.
	self.retryLoad = (query?:string):boolean => {

		if( destroyed ){
			return false;
		}

		const q	= (typeof query === 'string') ? query : self.lastValue;
		const st = states[q];

		if( !st || st.inFlight || !st.failed || !st.hasCursor ){
			return false;
		}

		startLoad(q,'retry');
		return true;
	};


	// Don't clear the active option (and cause unwanted dropdown scroll)
	// while applying a subsequent page of results.
	self.hook('instead','clearActiveOption',()=>{

		if( applying_more ){
			return;
		}

		return orig_clearActiveOption.call(self);
	});

	// override the canLoad method
	self.hook('instead','canLoad',(query:string)=>{

		const st = states[query];

		// first time the query has been seen - keep the core loadedSearches guard
		if( !st ){
			return orig_canLoad.call(self,query);
		}

		// a failed page keeps its committed cursor; allow a retry triggered by the
		// retry control, a scroll event or a direct load() call
		if( st.failed ){
			return true;
		}

		if( dispatch_mode === 'more' || dispatch_mode === 'retry' ){
			return canLoadMore(query);
		}

		// A search/preload load for a query whose first page is already cached is
		// served from the per-query cache by the refreshOptions() hook below; do
		// not refetch (and overwrite) the saved first page when switching back.
		if( st.loaded ){
			return false;
		}

		return orig_canLoad.call(self,query);
	});


	// Balance the core loading counter when a response does not go through
	// loadCallback() (stale, failed or destroyed requests).
	const settleLoading = ():void => {
		self.loading = Math.max(self.loading - 1, 0);
		if( !self.loading ){
			removeClasses(self.wrapper,self.settings.loadingClass);
		}
		self.refreshBusy();
	};


	// Confirm a successful page for its query: store the page in return order and
	// commit the cursor declared by setNextUrl() (or mark the stream exhausted
	// when the loader never declared a next cursor).
	const commitPage = (st:VirtualScrollQueryState, options:TomOption[]):void => {

		st.pages.push(options);
		st.loaded			= true;
		st.failed			= false;
		st.inFlight			= false;
		st.takenCursor		= undefined;

		if( st.nextProvided ){
			st.hasCursor	= !!st.cursor;
		}else{
			// The page was delivered without a following cursor: the taken cursor
			// is consumed and the source has no further page for this query.
			st.cursor		= null;
			st.hasCursor	= false;
		}

		st.nextProvided		= false;
	};


	// Reset the empty-query preload state to its first cursor. The discarded
	// preload never became the defaults, so clearing the search must be able to
	// request the first page again (this also clears core's loadedSearches guard).
	const resetPreloadState = ():void => {

		const st = getState('');
		const first_url = self.settings.firstUrl.call(self,'');

		st.cursor			= first_url;
		st.hasCursor		= true;
		st.takenCursor		= undefined;
		st.inFlight			= false;
		st.loaded			= false;
		st.paginated		= true;
		st.pages			= [];
		st.nextProvided		= false;
		st.failed			= false;

		delete self.loadedSearches[''];
	};


	// Handle a load() response bound to the request that originally issued it.
	const handlePageResponse = (
		ctx:PageRequest,
		options:TomOption[]|undefined,
		optgroups:TomOption[]|undefined,
		error:unknown,
		argCount:number,
	):void => {

		if( ctx.settled ){
			return;
		}
		ctx.settled = true;

		const st = states[ctx.query];

		// The component was destroyed while the request was in flight: never touch
		// the detached instance/DOM or its bookkeeping from a late callback.
		if( destroyed ){
			if( st ){
				st.inFlight = false;
			}
			return;
		}

		// Failure signal: an explicit error argument, or a bare callback() - the
		// conventional error path used by loaders (e.g. fetch().catch -> callback()).
		// A legitimate empty page is delivered as callback([]).
		const failed = !!error || argCount === 0;

		if( failed ){

			// Separate taking the cursor from confirming the page: roll the
			// reservation back to the committed cursor so retry fetches the same
			// page. The failed query keeps its state for the retry footer/control.
			if( st ){
				st.inFlight		= false;
				st.failed		= true;
				st.nextProvided	= false;
				st.cursor		= ctx.committedCursor;
				st.hasCursor	= ctx.committedHasNext;
			}

			settleLoading();

			if( ctx.query === self.lastValue && self.isOpen ){
				// Re-render so the retry footer replaces the loading indicator.
				self.refreshOptions(false);
			}
			return;
		}

		const isCurrent = ctx.query === self.lastValue;

		if( !isCurrent ){

			// Late response for a query the user has since moved away from. It is
			// merged into THAT query's own cache (its pages/cursor are saved
			// independently) but must never overwrite the displayed menu, the
			// loading state of the active query or another query's cursor.
			if( st && ctx.seq === st.seq ){
				commitPage(st, options || []);
			}
			settleLoading();

			// A discarded empty-query preload never became the snapshot defaults:
			// remove the 'preloaded' marker and reset to the first page so clearing
			// the search re-requests it.
			if( ctx.query === '' && !default_values_loaded ){
				self.wrapper.classList.remove('preloaded');
				resetPreloadState();
			}

			return;
		}

		// A newer request for the same query superseded this callback.
		if( st && ctx.seq !== st.seq ){
			settleLoading();
			return;
		}

		if( !st ){
			// Should not happen (the load hook creates the state), but stay safe.
			settleLoading();
			return;
		}

		// Confirm the page in the query's own state before touching the menu.
		const pageOptions:TomOption[] = options || [];
		const pageOptgroups:TomOption[] = optgroups || [];
		commitPage(st, pageOptions);

		applying_more = ctx.isMore;
		try{

			if( !ctx.isMore ){
				// First page of the active query. When searching (non-empty query),
				// keep selected items and HTML default options but remove the previous
				// query's remote options so they don't bleed into the results. For the
				// empty query, clearFilter keeps default_values + items.
				const activeFilter = ctx.query !== ''
					? (_option:TomOption, value:string) => self.items.indexOf(value) >= 0 || html_values.indexOf(value) >= 0
					: clearFilter;
				self.clearOptions(activeFilter);

				// The store now backs this query; the refreshOptions() hook must
				// not replay the page cache on top of the freshly applied page.
				store_query = ctx.query;
			}else if( load_more_opt ){
				const first_option = pageOptions[0];
				if( first_option !== undefined ){
					load_more_opt.dataset.value = first_option[self.settings.valueField] as string;
				}
			}

			orig_loadCallback.call( self, pageOptions, pageOptgroups);

			// After the initial preload (empty query), snapshot default_values and
			// option objects so they can be restored when the user clears search.
			if( !ctx.isMore && !default_values_loaded && ctx.query === '' ){
				default_values_loaded = true;
				default_values = Object.keys(self.options);
				default_pagination = st.cursor;
				default_options = Object.values(self.options);
			}

		}finally{
			applying_more = false;
		}

		// A page can add nothing new to the dropdown (e.g. all of its options are
		// already selected), leaving it too short to scroll. No scroll event would
		// then request the next page, so check straight away. A failed page waits
		// for an explicit retry instead of auto-looping.
		if( self.isOpen ){
			loadMoreIfNeeded();
		}
	};


	// load the next page if the dropdown is scrolled near its end
	const loadMoreIfNeeded = ():void => {

		if( destroyed ){
			return;
		}

		if( !self.settings.shouldLoadMore.call(self) ){
			return;
		}

		const query = self.lastValue;
		const st = states[query];

		// !important: this will get checked again in load() but we still need to
		// check here otherwise the in-flight guard below can't short-circuit
		if( !canLoadMore(query) ){
			return;
		}

		// don't call load() too much
		if( st && st.inFlight ){
			return;
		}

		startLoad(query,'more');
	};


	// Dispatch a load() for a pagination trigger with the right mode for canLoad().
	const startLoad = (query:string, mode:'first'|'more'|'retry'):void => {
		dispatch_mode = mode;
		self.load.call(self,query);
	};


	// bind the query (and request token) into the callback of each load() request -
	// loadCallback() alone cannot tell which request a response answers
	self.hook('instead','load',(query:string)=>{

		const st = getState(query);
		st.seq++;

		const ctx:PageRequest = {
			query,
			seq					: st.seq,
			isMore				: st.pages.length > 0,
			committedCursor		: st.cursor,
			committedHasNext	: st.hasCursor,
			settled				: false,
		};

		const loadingBefore		= self.loading;
		const outer_callback	= self.loadCallback;

		self.loadCallback = (...args:any[]):void => {
			handlePageResponse(ctx, args[0] as TomOption[]|undefined, args[1] as TomOption[]|undefined, args[2], args.length);
		};

		try{
			const result = orig_load.call( self, query );

			// Core load() returns without incrementing loading when canLoad() is
			// false (e.g. a cached query served from its page cache). Mark the
			// request as in flight only when core actually accepted it; an async
			// callback later settles the state.
			if( !ctx.settled ){
				st.inFlight = self.loading > loadingBefore;
			}

			return result;
		}catch( err ){
			// A synchronous loader failure still has to release the cursor and
			// balance the loading counter so the page stays retryable.
			handlePageResponse(ctx, undefined, undefined, err, 0);
			throw err;
		}finally{
			dispatch_mode		= 'first';
			self.loadCallback	= outer_callback;
		}
	});


	// fallback for loadCallback() invoked directly rather than through a load() request
	self.hook('instead','loadCallback',(options:TomOption[], optgroups:TomOption[]):void =>{

		const q		= self.lastValue;
		const st	= states[q];
		const ctx:PageRequest = {
			query				: q,
			seq					: st ? st.seq : 0,
			isMore				: !!st && st.pages.length > 0,
			committedCursor		: st ? st.cursor : undefined,
			committedHasNext	: st ? st.hasCursor : false,
			settled				: false,
		};
		handlePageResponse(ctx, options, optgroups, undefined, arguments.length);
	});


	// track that a preload was requested, so recovery from a discarded preload response
	// doesn't issue empty-query requests when preloading was never enabled
	self.hook('before','preload',()=>{
		preload_requested = true;
	});


	// Re-merge the active query's cached pages when returning to a query whose
	// options were replaced by another query (ab -> abc -> ab). The store is reset
	// to selected/markup options plus this query's confirmed pages, replayed in
	// return order; addOption() updates duplicate values in place while keeping
	// the $order of their first occurrence.
	const restoreQueryCache = ():void => {

		const q = self.lastValue;
		if( q === '' || store_query === q ){
			// The empty/preload query uses the default-values snapshot flow;
			// same-query refreshes (e.g. after loading another page) keep the store.
			return;
		}

		const st = states[q];
		if( !st || !st.loaded || st.pages.length === 0 ){
			return;
		}

		self.clearOptions((_option:TomOption, value:string) => self.items.indexOf(value) >= 0 || html_values.indexOf(value) >= 0);

		for( const page of st.pages ){
			self.addOptions(page);
		}

		store_query = q;
	};


	// as the “loading_more” element will be removed from the dropdown,
	// we activate the previous option if needed
	// to avoid the dropdown being scrolled back to the first one
	self.hook('before','refreshOptions',()=>{

		restoreQueryCache();

		if (self.activeOption && "option" !== self.activeOption.getAttribute("role")) {
			self.setActiveOption(self.activeOption.previousElementSibling as HTMLElement);
		}

	});


	// add templates to dropdown
	//	loading_more if we have another cursor in the queue
	//	load_error if the last page request failed (with a retry control)
	//	no_more_results if the server signalled the end of the stream
	self.hook('after','refreshOptions',()=>{

		const query		= self.lastValue;
		const st		= states[query];
		var option:HTMLElement|null	= null;

		if( st && st.failed && st.paginated ){

			option = self.render('load_error',{query:query});

		}else if( canLoadMore(query) ){

			option = self.render('loading_more',{query:query});
			if( option ){
				option.setAttribute('data-selectable',''); // so that navigating dropdown with [down] keypresses can navigate to this node
				load_more_opt = option;
			}

		}else if( st && st.paginated && st.loaded && !dropdown_content.querySelector('.no-results') ){
			option = self.render('no_more_results',{query:query});
		}

		if( option ){
			addClasses(option,self.settings.optionClass);
			dropdown_content.append( option );
		}

	});


	// Restore preloaded options and pagination when clearing search
	const restoreDefaults = ():void => {

		if( !default_values_loaded ) {
			// There is nothing to restore. If a preload was requested but its response was
			// discarded as stale (which removes the 'preloaded' class), request it again so the
			// first page is fetched; if a preload is still in flight, or was never requested at
			// all, do nothing - clearing the search must not issue requests of its own.
			if( preload_requested && !self.wrapper.classList.contains('preloaded') && self.isFocused ){
				self.preload();
			}
			return;
		}

		// Re-add preloaded option objects (clearOptions can only remove, not restore)
		self.addOptions(default_options);
		// Remove any search results that are not part of the preloaded defaults
		self.clearOptions(clearFilter);
		store_query = '';

		if( default_pagination !== undefined ){
			const st = getState('');
			st.cursor		= default_pagination;
			st.hasCursor	= !!default_pagination;
			st.paginated	= true;
		}
	};

	self.on('type',(query:string) => {
		if( query === '' ){
			restoreDefaults();
			self.refreshOptions(false);
		}
	});

	self.on('dropdown_close', restoreDefaults);


	// Retry clicks from the load_error footer (delegated so re-renders keep working)
	const onDropdownContentClick = (evt:MouseEvent):void => {

		const retry_el = parentMatch(evt.target as HTMLElement, '[data-action="retry-load-more"]', dropdown_content);
		if( retry_el ){
			evt.preventDefault();
			self.retryLoad(self.lastValue);
		}
	};

	// add scroll listener and default templates
	self.on('initialize',()=>{
		html_values = Object.keys(self.options);
		default_values = Object.keys(self.options);
		dropdown_content = self.dropdown_content;

		// default templates
		self.settings.render = Object.assign({}, {
			loading_more:() => {
				return `<div class="loading-more-results">Loading more results ... </div>`;
			},
			no_more_results:() =>{
				return `<div class="no-more-results">No more results</div>`;
			},
			load_error:() =>{
				return `<div class="load-error-results" role="alert">Failed to load more results. <button type="button" class="retry-load-more" data-action="retry-load-more">Retry</button></div>`;
			}
		},self.settings.render);


		// watch dropdown content scroll position
		dropdown_content.addEventListener('scroll',loadMoreIfNeeded);
		dropdown_content.addEventListener('click',onDropdownContentClick);

		// stop reacting to late callbacks and release listeners after destroy
		self.on('destroy',()=>{
			destroyed = true;
			dropdown_content.removeEventListener('scroll',loadMoreIfNeeded);
			dropdown_content.removeEventListener('click',onDropdownContentClick);
		});
	});

};
