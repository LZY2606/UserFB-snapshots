
describe('plugin: virtual_scroll', function() {


	function DataProvider(query,page=0){
		var data = [];

		for( let i =0; i < 20; i++){
			data.push({value:`${query}-${page}-${i}`});
		}

		return {data:data,next_page:page+1};
	}


	it_n('throws error without firstUrl setting', ()=> {

		let errors = 0 ;
		try {
			setup_test('<input>', {plugins: ['virtual_scroll']});
		} catch (error) {
			errors++;
		}

		assert.equal(errors,1);
	});

	it_n('load more data while scrolling',async ()=>{

		let load_calls = 0;

		const test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			loadThrottle: 1,
			maxOptions: 30,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				load_calls++;
				var url_params		= this.getUrl(query);
				var data			= DataProvider(url_params[0],url_params[1]);
				// The local source serves two pages per query and then signals the end
				// with a null cursor (maxOptions only limits how many options render).
				this.setNextUrl(query, url_params[1] < 1 ? [query,url_params[1]+1] : null);
				callback(data.data);
			}
		});

		let executor = (resolve) => test.instance.on('load', () => {
			test.instance.off('load');
			resolve();
		});

		// load first set of data for "a"
		let dataLoaded = new Promise(executor);
		await asyncClick(test.instance.control);
		await asyncType('a');
		await dataLoaded;
		assert.equal( Object.keys(test.instance.options).length,20,'should load first set of data');
		const loadingMoreIndicator = test.instance.dropdown_content.querySelector('.loading-more-results');
		assert.isNotNull( loadingMoreIndicator, 'should have loading_more template');
		assert.equal( test.instance.dropdown_content.querySelectorAll('.no-more-results').length, 0 ,'should not have no-more-results template');
		assert.equal( test.instance.dropdown_content.querySelectorAll('.option').length, 21 ,'Should display 20 options plus .loading-more-results');

		assert.equal( load_calls, 1);

		const lastOption = loadingMoreIndicator.previousElementSibling;

		// load second set of data for "a"
		dataLoaded = new Promise(executor);
		test.instance.setActiveOption(loadingMoreIndicator); // scroll to bottom
		await dataLoaded;
		assert.equal( Object.keys(test.instance.options).length, 40,'should load second set of data');
		assert.equal( lastOption, test.instance.activeOption, 'previous dataset’s last option should be active')
		assert.equal( test.instance.dropdown_content.querySelectorAll('.loading-more-results').length, 0, 'should not have loading_more template');
		assert.equal( test.instance.dropdown_content.querySelectorAll('.no-more-results').length, 1 ,'should have no-more-results template');
		assert.equal( test.instance.dropdown_content.querySelectorAll('.option').length, 31 ,'Should display 30 options plus .no-more-results');
		assert.equal( load_calls, 2);


		// don't load any more data for "a"
		test.instance.scroll(2000,'auto'); // scroll to bottom
		await waitFor(500); // wait for scroll + more data to load
		assert.equal( Object.keys(test.instance.options).length, 40,'should not have more data');
		assert.equal( load_calls, 2);


		// load first set of data for "b"
		dataLoaded = new Promise(executor);
		await asyncType('\bb');
		await dataLoaded;
		assert.equal( Object.keys(test.instance.options).length,20,'should load new set of data for "b"');
		assert.equal( load_calls, 3);
	});



	it_n('keyboard navigation',async ()=>{

		var load_calls = 0;

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			loadThrottle: 1,
			maxOptions: 30,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				load_calls++;
				var url_params		= this.getUrl(query);
				var data			= DataProvider(url_params[0],url_params[1]);
				this.setNextUrl(query, url_params[1] < 1 ? [query,url_params[1]+1] : null);
				callback(data.data);
			},
			shouldLoadMore:function(){
				if( this.activeOption && this.activeOption == this.dropdown_content.querySelector('.loading-more-results') ){
					return true;
				}
				return false;
			}
		});

		// load first set of data for "a"
		await asyncClick(test.instance.control);
		await asyncType('a');
		await waitFor(100); // wait for data to load

		var loading_more = test.instance.dropdown_content.querySelector('.loading-more-results');
		assert.equal( Object.keys(test.instance.options).length,20,'should load first set of data');
		assert.isOk( loading_more, 'should have loading-more-reuslts template');
		assert.equal( test.instance.dropdown_content.querySelectorAll('.no-more-results').length, 0 ,'should not have no-more-results template');
		assert.equal( test.instance.dropdown_content.querySelectorAll('.option').length, 21 ,'Should display 20 options plus .loading-more-results');

		assert.equal( load_calls, 1);

		// get index of loading_more tempalte
		var selectable	= test.instance.selectable();
		var index		= [].indexOf.call(selectable, loading_more);


		var len = test.instance.selectable().length - 1;
		for(var i = 0; i < len; i ++ ){
			await asyncType('[down]');
		}

		await waitFor(500); // wait for scroll + more data to load


		var selectable	= test.instance.selectable();
		var index		= [].indexOf.call(selectable, test.instance.activeOption);
		assert.equal(index,index,'active option should be first of newest options');
		assert.equal( Object.keys(test.instance.options).length, 40,'should load second set of data');
		assert.equal( test.instance.dropdown_content.querySelectorAll('.loading-more-results').length, 0, 'should not have loading-more-reuslts template');
		assert.equal( test.instance.dropdown_content.querySelectorAll('.no-more-results').length, 1 ,'should have no-more-results template');
		assert.equal( test.instance.dropdown_content.querySelectorAll('.option').length, 31 ,'Should display 30 options plus .no-more-results');
		assert.equal( load_calls, 2);

	});


	it_n('restore preloaded options after search is cleared',async ()=>{

		var load_calls = 0;

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			preload: true,
			loadThrottle: 1,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				load_calls++;
				var url_params		= this.getUrl(query);
				var data			= DataProvider(url_params[0],url_params[1]);
				this.setNextUrl(query,[query,url_params[1]+1]);
				callback(data.data);
			}
		});

		// wait for preload to complete
		await waitFor(100);
		assert.equal( Object.keys(test.instance.options).length, 20, 'should have preloaded options');
		assert.equal( load_calls, 1);

		// search for "a"
		await asyncClick(test.instance.control);
		await asyncType('a');
		await waitFor(100);
		assert.equal( load_calls, 2);

		// clear search - preloaded options should be restored
		await asyncType('\b');
		await waitFor(100);
		assert.equal( Object.keys(test.instance.options).length, 20, 'should restore preloaded options after clearing search');

		// verify none of the search results leaked through
		var option_keys = Object.keys(test.instance.options);
		var has_search_results = option_keys.some(k => k.startsWith('a-'));
		assert.isFalse( has_search_results, 'should not contain stale search results');
	});


	it_n('recovers when a stale preload response resolves after a search has already started',async ()=>{

		var load_calls = 0;
		var resolvePreload;

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			preload: 'focus',
			loadThrottle: 1,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				load_calls++;
				var url_params		= this.getUrl(query);
				var self			= this;

				// Hold back the preload's response so it can be resolved later, after the user
				// has already started (and received results for) a search - simulating a slow
				// network response for a request fired on focus, immediately followed by typing.
				if( query === '' ){
					resolvePreload = function(){
						var data = DataProvider(url_params[0],url_params[1]);
						self.setNextUrl(query,[query,url_params[1]+1]);
						callback(data.data);
					};
					return;
				}

				var data = DataProvider(url_params[0],url_params[1]);
				this.setNextUrl(query,[query,url_params[1]+1]);
				callback(data.data);
			}
		});

		// Focus triggers the preload, but its response is deliberately not resolved yet.
		await asyncClick(test.instance.control);
		assert.equal( load_calls, 1, 'preload should have been requested');

		// Type a search before the preload resolves - this fetches and displays its own results.
		await asyncType('a');
		await waitFor(100);
		assert.equal( load_calls, 2, 'search should have been requested');
		assert.equal( Object.keys(test.instance.options).length, 20, 'should show only the search results');

		// The stale preload response now lands, after the query has already moved on.
		// It must be discarded without touching the options displayed for the active search.
		resolvePreload();
		await waitFor(100);
		assert.deepEqual( Object.keys(test.instance.options), DataProvider('a',0).data.map(o=>o.value), 'search results should be unchanged after the stale preload response resolves');

		// Clearing the search re-requests the preload, since the discarded response never
		// delivered it.
		await asyncType('\b');
		await waitFor(100);
		assert.equal( load_calls, 3, 'clearing the search should re-request the preload since it never completed');

		// The re-requested preload resolves; it must deliver the first page.
		resolvePreload();
		await waitFor(100);
		assert.property( test.instance.options, '-0-0', 'recovery should reload the preload from the first page');
		assert.deepEqual( Object.keys(test.instance.options), DataProvider('',0).data.map(o=>o.value), 'recovery should restore exactly the first page of preload results');
	});


	it_n('discards a search response that resolves after the input has been cleared',async ()=>{

		var load_calls = 0;
		var resolvers = {};

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			preload: 'focus',
			loadThrottle: 1,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				load_calls++;
				var url_params		= this.getUrl(query);
				var self			= this;

				// Hold back every response so they can be resolved out of order.
				resolvers[query] = function(){
					var data = DataProvider(url_params[0],url_params[1]);
					self.setNextUrl(query,[query,url_params[1]+1]);
					callback(data.data);
				};
			}
		});

		// Focus fires the preload; typing fires a search; both responses are still pending.
		await asyncClick(test.instance.control);
		await asyncType('a');
		await waitFor(100);
		assert.equal( load_calls, 2, 'preload and search should have been requested');

		// Clear the input while both requests are in flight.
		await asyncType('\b');
		await waitFor(100);
		assert.equal( load_calls, 2, 'clearing while the preload is still in flight should not issue another request');

		// The search response resolves while the input is empty - it must not be applied,
		// and it must not be captured as the preload defaults.
		resolvers['a']();
		await waitFor(100);
		assert.equal( Object.keys(test.instance.options).filter(v => v.indexOf('a-') === 0).length, 0, 'stale search results should not be applied');

		// The real preload response resolves and becomes the defaults.
		resolvers['']();
		await waitFor(100);
		assert.deepEqual( Object.keys(test.instance.options), DataProvider('',0).data.map(o=>o.value), 'preload results should be applied once resolved');

		// Search again and clear - the restored defaults must be the preload results,
		// not the stale search results.
		await asyncType('b');
		await waitFor(100);
		resolvers['b']();
		await waitFor(100);
		await asyncType('\b');
		await waitFor(100);

		assert.property( test.instance.options, '-0-0', 'clearing the search should restore the preloaded defaults');
		assert.equal( Object.keys(test.instance.options).filter(v => v.indexOf('b-') === 0).length, 0, 'clearing the search should remove the search results');
	});


	it_n('does not issue an empty-query request when preload is disabled',async ()=>{

		var loaded_queries = [];

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			loadThrottle: 1,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				loaded_queries.push(query);
				var url_params		= this.getUrl(query);
				var data			= DataProvider(url_params[0],url_params[1]);
				this.setNextUrl(query,[query,url_params[1]+1]);
				callback(data.data);
			}
		});

		// Search, then clear the input while still focused.
		await asyncClick(test.instance.control);
		await asyncType('a');
		await waitFor(100);
		await asyncType('\b');
		await waitFor(100);

		// Close the dropdown as well - restoreDefaults() also runs on dropdown_close.
		test.instance.close();
		await waitFor(100);

		assert.deepEqual( loaded_queries, ['a'], 'clearing the search or closing the dropdown should not request the empty query');
	});


	it_n('virtual scroll works after clearing search',async ()=>{

		var load_calls = 0;

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			preload: true,
			loadThrottle: 1,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				load_calls++;
				var url_params		= this.getUrl(query);
				var data			= DataProvider(url_params[0],url_params[1]);
				this.setNextUrl(query,[query,url_params[1]+1]);
				callback(data.data);
			}
		});

		// wait for preload
		await waitFor(100);
		assert.equal( load_calls, 1);

		// search and clear
		await asyncClick(test.instance.control);
		await asyncType('a');
		await waitFor(100);
		await asyncType('\b');
		await waitFor(100);

		// scroll to bottom - should trigger loading more
		test.instance.scroll(1000,'auto');
		await waitFor(500);
		assert.isAbove( Object.keys(test.instance.options).length, 20, 'should load more options after clearing search and scrolling');
	});


	it_n('keep default options',async ()=>{


		var test = setup_test('AB_Multi',{
			plugins:['virtual_scroll'],
			loadThrottle: 1,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				callback({});
			}
		});

		const values_before = Object.keys(test.instance.options);

		// load first set of data for "a"
		await asyncClick(test.instance.control);
		await asyncType('a');
		await waitFor(100); // wait for data to load
		assert.deepEqual( Object.keys(test.instance.options), values_before);
	});

	it_n('loads the next page when a page adds no new options',async ()=>{

		// 25 options, served 10 per page, with the first 20 already selected in the markup
		var options		= [];
		for( let i = 0; i < 25; i++ ){
			options.push({value:`option-${i}`});
		}

		var selected	= options.slice(0,20).map(o => `<option value='${o.value}' selected>${o.value}</option>`).join('');
		var load_calls	= 0;

		var test = setup_test(`<select multiple>${selected}</select>`,{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			hideSelected: false,
			preload: true,
			loadThrottle: 1,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				load_calls++;
				var url_params	= this.getUrl(query);
				var page		= url_params[1];
				var next_page	= (page+1)*10 < options.length ? [query,page+1] : null;
				this.setNextUrl(query,next_page);
				callback(options.slice(page*10,(page+1)*10));
			}
		});

		await waitFor(100); // wait for preload: the first page, all already selected
		assert.equal( load_calls, 1 );

		await asyncClick(test.instance.control);
		test.instance.scroll(2000,'auto'); // scroll to the end of the list, once
		await waitFor(500); // wait for scroll + more data to load

		assert.equal( load_calls, 3, 'the second page adds nothing new, so the third page should load without further scrolling' );
		assert.equal( Object.keys(test.instance.options).length, 25, 'should load every option' );
	});


	// ------------------------------------------------------------------
	// Retryable cursors, per-query state and merge semantics
	// ------------------------------------------------------------------

	// Activate the loading_more sentinel the same way the scroll/keyboard tests do;
	// the browser (and the jsdom runner) turns the resulting scroll into a loadMore.
	async function activateLoadMore(test){
		var indicator = test.instance.dropdown_content.querySelector('.loading-more-results');
		assert.isOk( indicator, 'loading-more indicator should be present' );
		test.instance.setActiveOption(indicator);
		await waitFor(150);
	}

	function optionOrder(instance){
		return Array.prototype.map.call(
			instance.dropdown_content.querySelectorAll('[role="option"]'),
			function(el){ return el.dataset.value; }
		);
	}


	it_n('retries a failed page with the same cursor and merges the successful page',async ()=>{

		var requested_cursors	= [];
		var pending				= {};

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			loadThrottle: 1,
			maxOptions: null,
			firstUrl: function(query){
				return {q:query,page:0};
			},
			load: function(query, callback) {
				var cursor	= this.getUrl(query);
				requested_cursors.push(cursor);
				var key		= query+':'+cursor.page;
				var self	= this;

				// The local loader keeps each response under its query:page key so the
				// test can fail or resolve it on demand (out-of-order control).
				pending[key] = function(succeed){
					if( succeed === false ){
						callback(); // conventional failure signal: callback() with no options
						return;
					}
					var data = [];
					for( var i = 0; i < 4; i++ ){
						data.push({value: query+'-p'+cursor.page+'-i'+i});
					}
					var next = cursor.page < 1 ? {q:query,page:cursor.page+1} : null;
					self.setNextUrl(query,next);
					callback(data);
				};
			}
		});

		await asyncClick(test.instance.control);
		await asyncType('a');
		await waitFor(100);
		pending['a:0'](true);
		await waitFor(100);
		assert.equal( Object.keys(test.instance.options).length, 4, 'first page should load' );
		assert.deepEqual( requested_cursors, [{q:'a',page:0}] );

		// Request the second page (cursor {q:a,page:1}).
		await activateLoadMore(test);
		assert.deepEqual( requested_cursors, [{q:'a',page:0},{q:'a',page:1}], 'page 2 uses the committed cursor' );
		assert.isOk( pending['a:1'], 'page 2 request should be pending' );

		// The page fails: the cursor must remain retryable instead of being consumed.
		pending['a:1'](false);
		await waitFor(100);
		assert.equal( test.instance.loading, 0, 'loading counter should be balanced after failure' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.load-error-results').length, 1, 'retry footer should be rendered' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.retry-load-more').length, 1, 'retry button should be rendered' );

		// Activating the retry control re-requests the exact same cursor.
		var retryBtn = test.instance.dropdown_content.querySelector('.retry-load-more');
		retryBtn.click();
		await waitFor(100);
		assert.deepEqual( requested_cursors, [
			{q:'a',page:0},{q:'a',page:1},{q:'a',page:1}
		], 'retry must request the same cursor again' );

		// Resolve the retried request (the loader re-registered pending['a:1']).
		pending['a:1'](true);
		await waitFor(100);
		assert.equal( Object.keys(test.instance.options).length, 8, 'both pages should be merged after retry' );
		assert.deepEqual( optionOrder(test.instance), [
			'a-p0-i0','a-p0-i1','a-p0-i2','a-p0-i3',
			'a-p1-i0','a-p1-i1','a-p1-i2','a-p1-i3'
		], 'successful pages merge in return order' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.load-error-results').length, 0, 'error footer cleared after success' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.no-more-results').length, 1, 'the final cursor is null' );
	});


	it_n('keeps loaded pages and the next cursor independent per query when switching ab -> abc -> ab',async ()=>{

		var cursors	= [];
		var pending	= {};
		var pages	= {
			'ab': [
				[{value:'ab-p0-0'},{value:'ab-p0-1'},{value:'ab-p0-2'}],
				[{value:'ab-p1-0'},{value:'ab-p1-1'},{value:'ab-p1-2'}]
			],
			'abc': [
				[{value:'abc-p0-0'},{value:'abc-p0-1'},{value:'abc-p0-2'}],
				[{value:'abc-p1-0'},{value:'abc-p1-1'}]
			]
		};

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			loadThrottle: 1,
			maxOptions: null,
			firstUrl: function(query){
				return {q:query,page:0};
			},
			load: function(query, callback) {
				var cursor	= this.getUrl(query);
				cursors.push(query+':'+cursor.page);
				var self	= this;
				pending[query+':'+cursor.page] = function(){
					var table	= pages[query] || [];
					var data	= table[cursor.page] || [];
					var next	= cursor.page+1 < table.length ? {q:query,page:cursor.page+1} : null;
					self.setNextUrl(query,next);
					callback(data);
				};
			}
		});

		await asyncClick(test.instance.control);
		await asyncType('ab');
		await waitFor(100);
		pending['ab:0']();
		await waitFor(100);
		assert.deepEqual( optionOrder(test.instance), ['ab-p0-0','ab-p0-1','ab-p0-2'], 'ab first page displayed' );

		// ab page 2 is requested and left in flight.
		await activateLoadMore(test);
		assert.isOk( pending['ab:1'], 'ab page 2 pending' );

		// Switch to abc; its first page is also left in flight.
		await asyncType('c');
		await waitFor(100);
		assert.equal( test.instance.control_input.value, 'abc' );
		assert.isOk( pending['abc:0'], 'abc first page pending' );
		assert.equal( test.instance.loading, 2, 'both queries have an in-flight request' );

		// abc answers first and becomes the visible menu.
		pending['abc:0']();
		await waitFor(100);
		assert.deepEqual( optionOrder(test.instance), ['abc-p0-0','abc-p0-1','abc-p0-2'], 'abc results displayed' );

		// The late ab page 2 lands while abc is active. It must not touch the menu.
		pending['ab:1']();
		await waitFor(100);
		assert.equal( test.instance.loading, 0, 'late callback balances its own request' );
		assert.deepEqual( optionOrder(test.instance), ['abc-p0-0','abc-p0-1','abc-p0-2'], 'late ab callback must not overwrite the abc menu' );

		// Remove the trailing c to return to ab: its pages are restored from cache,
		// its cursor is preserved and no new request is issued.
		var cursorsBefore	= cursors.length;
		await asyncType('\b');
		await waitFor(100);
		assert.equal( test.instance.control_input.value, 'ab' );
		assert.equal( cursors.length, cursorsBefore, 'returning to a cached query must not refetch' );
		assert.deepEqual( optionOrder(test.instance), [
			'ab-p0-0','ab-p0-1','ab-p0-2','ab-p1-0','ab-p1-1','ab-p1-2'
		], 'ab loaded pages restored in return order' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.no-more-results').length, 1, 'ab reached its saved end cursor' );

		// Switch back to abc: its first page is cached and its independent page-1 cursor works.
		await asyncType('c');
		await waitFor(100);
		assert.equal( test.instance.control_input.value, 'abc' );
		assert.deepEqual( optionOrder(test.instance), ['abc-p0-0','abc-p0-1','abc-p0-2'], 'abc cache restored' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.loading-more-results').length, 1, 'abc saved next cursor still offered' );
		await activateLoadMore(test);
		assert.deepEqual( cursors.slice(-1), ['abc:1'], 'abc page 2 is requested from its own cursor, not the ab cursor' );
		pending['abc:1']();
		await waitFor(100);
		assert.deepEqual( optionOrder(test.instance), ['abc-p0-0','abc-p0-1','abc-p0-2','abc-p1-0','abc-p1-1'], 'abc page 2 merged' );
	});


	it_n('updates a duplicate value in place and keeps its first-occurrence position',async ()=>{

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			loadThrottle: 1,
			maxOptions: null,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				var url		= this.getUrl(query);
				var page	= url[1];
				this.setNextUrl(query, page < 1 ? [query,page+1] : null);
				if( page === 0 ){
					callback([
						{value:'d-1'},
						{value:'d-dup', text:'duplicate v1'},
						{value:'d-2'}
					]);
				}else{
					callback([
						{value:'d-3'},
						{value:'d-dup', text:'duplicate v2 updated'},
						{value:'d-4'}
					]);
				}
			}
		});

		await asyncClick(test.instance.control);
		await asyncType('d');
		await waitFor(100);
		assert.deepEqual( optionOrder(test.instance), ['d-1','d-dup','d-2'] );

		await activateLoadMore(test);
		await waitFor(100);

		assert.equal( Object.keys(test.instance.options).length, 5, 'duplicate value is merged into one option' );
		assert.equal( test.instance.options['d-dup'].text, 'duplicate v2 updated', 'duplicate payload updates the existing option' );
		assert.deepEqual( optionOrder(test.instance), ['d-1','d-dup','d-2','d-3','d-4'], 'pages merge in return order' );
		assert.equal( optionOrder(test.instance).indexOf('d-dup'), 1, 'duplicate keeps the position of its first occurrence' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('[role="option"][data-value="d-dup"]').length, 1, 'only one node is rendered for the duplicate' );
	});


	it_n('uses the server cursor, not maxOptions, to decide whether another page exists',async ()=>{

		var load_calls	= 0;

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			loadThrottle: 1,
			maxOptions: 2,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				load_calls++;
				var url		= this.getUrl(query);
				var page	= url[1];
				this.setNextUrl(query, page < 2 ? [query,page+1] : null);
				var data = [];
				for( var i = 0; i < 3; i++ ){
					data.push({value:'m-p'+page+'-i'+i});
				}
				callback(data);
			},
			shouldLoadMore:function(){
				// Drive exactly one page per sentinel activation; the plugin's own
				// post-page re-check is covered by the "page adds no new options" test.
				if( this.activeOption && this.activeOption == this.dropdown_content.querySelector('.loading-more-results') ){
					return true;
				}
				return false;
			}
		});

		await asyncClick(test.instance.control);
		await asyncType('m');
		await waitFor(100);

		assert.equal( test.instance.dropdown_content.querySelectorAll('[role="option"]').length, 2, 'maxOptions caps the rendered options' );
		assert.equal( Object.keys(test.instance.options).length, 3, 'the full page stays in the options store' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.loading-more-results').length, 1, 'the display cap must not hide the next cursor' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.no-more-results').length, 0 );

		await activateLoadMore(test);
		assert.equal( load_calls, 2, 'second page fetched despite the display cap' );
		assert.equal( Object.keys(test.instance.options).length, 6 );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.loading-more-results').length, 1, 'cursor for page 3 still available' );

		await activateLoadMore(test);
		assert.equal( load_calls, 3, 'third page fetched' );
		assert.equal( Object.keys(test.instance.options).length, 9, 'every page is stored' );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.loading-more-results').length, 0 );
		assert.equal( test.instance.dropdown_content.querySelectorAll('.no-more-results').length, 1, 'end is signalled only by the null cursor' );
	});


	it_n('retains selected items that are not present in the current page',async ()=>{

		var test = setup_test('<select multiple><option value="keep" selected>keep</option></select>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			loadThrottle: 1,
			maxOptions: null,
			firstUrl: function(query){
				return [query,0];
			},
			load: function(query, callback) {
				this.getUrl(query);
				this.setNextUrl(query,null);
				var data = [];
				for( var i = 0; i < 3; i++ ){
					data.push({value:'z-'+i});
				}
				callback(data);
			}
		});

		assert.deepEqual( test.instance.items, ['keep'], 'markup selected value is an item' );
		assert.isOk( test.instance.control.querySelector('[data-ts-item][data-value="keep"]'), 'selected tag rendered before search' );

		await asyncClick(test.instance.control);
		await asyncType('z');
		await waitFor(100);

		assert.deepEqual( test.instance.items, ['keep'], 'selected item survives the remote page load' );
		assert.isOk( test.instance.options['keep'], 'selected option data is retained' );
		assert.isOk( test.instance.control.querySelector('[data-ts-item][data-value="keep"]'), 'selected tag stays rendered while page results show' );
		assert.deepEqual( optionOrder(test.instance), ['z-0','z-1','z-2'], 'the menu shows only the current page' );
	});


	it_n('does not throw when pending callbacks resolve after the component is destroyed',async ()=>{

		var callbacks = {};

		var test = setup_test('<input>',{
			plugins:['virtual_scroll'],
			labelField: 'value',
			valueField: 'value',
			searchField: 'value',
			loadThrottle: 0,
			firstUrl: function(query){
				return {q:query,page:0};
			},
			load: function(query, callback) {
				callbacks[query] = callback;
			}
		});

		await asyncClick(test.instance.control);
		await asyncType('ab');
		await waitFor(50);
		assert.isFunction( callbacks['ab'], 'request should be pending' );

		assert.doesNotThrow(function(){
			test.instance.destroy();
		});
		assert.isFalse( document.body.contains(test.instance.wrapper), 'wrapper removed on destroy' );

		// A late success and a late failure after destruction must be swallowed.
		assert.doesNotThrow(function(){
			callbacks['ab']([{value:'ab-0',text:'ab'}]);
		});
		assert.doesNotThrow(function(){
			callbacks['ab'](undefined, undefined, new Error('late failure after destroy'));
		});
		await waitFor(50);
	});
});
