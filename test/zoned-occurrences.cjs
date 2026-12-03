/**
 * zoned-occurrences.cjs
 *
 * Exercises the production Calendar.js zoned-recurrence mode through the same public surface
 * the browser uses (addEvent / getOccurrences / editOccurrence / resetOccurrence /
 * setDisplayTimeZone) and through the real day/week/month view render + click-edit paths.
 *
 * The only test double is a minimal in-memory DOM platform boundary (document/window); the
 * production event store, recurrence expansion, Intl calculations and view algorithms all run
 * unchanged inside the same VM realm as task_support/load.cjs.
 */

const vm = require( "node:vm" );
const fs = require( "node:fs" );
const path = require( "node:path" );

const INIT_MARKER = "        if ( isDefinedString( _parameter_ElementID ) || isDefinedDOMElement( _parameter_ElementID ) ) {";

function createStyle() {
    const target = {
        removeProperty() {},
        setProperty() {},
        getPropertyValue() {
            return "";
        }
    };
    return new Proxy( target, {
        set( propertyTarget, property, value ) {
            propertyTarget[ property ] = value;
            return true;
        },
        get( propertyTarget, property ) {
            return propertyTarget[ property ];
        }
    } );
}

function collectAll( root, predicate, matches = [] ) {
    for ( const child of root.children ) {
        if ( predicate( child ) ) {
            matches.push( child );
        }
        collectAll( child, predicate, matches );
    }
    return matches;
}

// Emulates a live HTMLCollection: indexed access and length re-evaluate against the current tree.
function createLiveCollection( root, predicate ) {
    const materialize = () => collectAll( root, predicate );
    return new Proxy( [], {
        get( target, property ) {
            if ( property === "length" ) {
                return materialize().length;
            }
            if ( property === Symbol.iterator ) {
                return function* () {
                    const snapshot = materialize();
                    for ( const item of snapshot ) {
                        yield item;
                    }
                };
            }
            if ( typeof property === "string" && /^\d+$/.test( property ) ) {
                return materialize()[ Number( property ) ];
            }
            if ( typeof property === "string" ) {
                const snapshot = materialize();
                if ( typeof snapshot[ property ] === "function" ) {
                    return snapshot[ property ].bind( snapshot );
                }
                return snapshot[ property ];
            }
            return Reflect.get( target, property );
        },
        has( target, property ) {
            if ( typeof property === "string" && /^\d+$/.test( property ) ) {
                return Number( property ) < materialize().length;
            }
            return Reflect.has( target, property );
        }
    } );
}

class FakeElement {
    constructor( tagName ) {
        this.tagName = String( tagName ).toUpperCase();
        this.nodeName = this.tagName;
        this.nodeType = 1;
        this.children = [];
        this.childNodes = [];
        this.attributes = {};
        this.style = createStyle();
        this.className = "";
        this.id = "";
        this._rawHtml = "";
        this.innerText = "";
        this.value = "";
        this.checked = false;
        this.type = "";
        this.name = "";
        this.disabled = false;
        this.offsetHeight = 1440;
        this.offsetWidth = 1440;
        this.offsetTop = 0;
        this.offsetLeft = 0;
        this.scrollTop = 0;
        this.scrollWidth = 1440;
        this.parentNode = null;
        this._eventListeners = {};
        // Production sometimes holds these as detached references and invokes them without the node.
        this.appendChild = this.appendChild.bind( this );
        this.removeChild = this.removeChild.bind( this );
        this.contains = this.contains.bind( this );
        this.getElementsByClassName = this.getElementsByClassName.bind( this );
        this.getElementsByTagName = this.getElementsByTagName.bind( this );
        this.setAttribute = this.setAttribute.bind( this );
        this.getAttribute = this.getAttribute.bind( this );
        this.addEventListener = this.addEventListener.bind( this );
        this.removeEventListener = this.removeEventListener.bind( this );
        this.dispatchEvent = this.dispatchEvent.bind( this );
        this.cloneNode = this.cloneNode.bind( this );
    }

    appendChild( child ) {
        child.parentNode = this;
        this.children.push( child );
        this.childNodes.push( child );
        return child;
    }

    removeChild( child ) {
        const childIndex = this.children.indexOf( child );
        if ( childIndex !== -1 ) {
            this.children.splice( childIndex, 1 );
            this.childNodes.splice( this.childNodes.indexOf( child ), 1 );
            child.parentNode = null;
        }
        return child;
    }

    contains( node ) {
        if ( node === this ) {
            return true;
        }

        for ( const child of this.children ) {
            if ( child.contains( node ) ) {
                return true;
            }
        }

        return false;
    }

    getElementsByClassName( className ) {
        return createLiveCollection( this, ( element ) =>
            String( element.className ).split( /\s+/ ).indexOf( className ) !== -1 );
    }

    getElementsByTagName( tagName ) {
        const wanted = tagName === "*" ? null : String( tagName ).toUpperCase();
        return createLiveCollection( this, ( element ) => wanted === null || element.tagName === wanted );
    }

    setAttribute( name, value ) {
        this.attributes[ name ] = String( value );
        if ( name === "id" ) {
            this.id = String( value );
        }
    }

    getAttribute( name ) {
        return this.attributes.hasOwnProperty( name ) ? this.attributes[ name ] : null;
    }

    addEventListener( eventName, handler ) {
        if ( !this._eventListeners.hasOwnProperty( eventName ) ) {
            this._eventListeners[ eventName ] = [];
        }
        this._eventListeners[ eventName ].push( handler );
    }

    removeEventListener( eventName, handler ) {
        if ( this._eventListeners.hasOwnProperty( eventName ) ) {
            const handlers = this._eventListeners[ eventName ];
            const index = handlers.indexOf( handler );
            if ( index !== -1 ) {
                handlers.splice( index, 1 );
            }
        }
    }

    dispatchEvent( event ) {
        const handlers = this._eventListeners[ event.type ] || [];
        for ( const handler of handlers.slice() ) {
            handler.call( this, event );
        }
        if ( typeof this[ "on" + event.type ] === "function" ) {
            this[ "on" + event.type ].call( this, event );
        }
        return true;
    }

    click() {
        this.dispatchEvent( { type: "click", preventDefault() {}, stopPropagation() {} } );
    }

    cloneNode() {
        const clone = new FakeElement( this.tagName );
        clone.type = this.type;
        clone.className = this.className;
        return clone;
    }

    // Production rebuilds containers with innerHTML assignments; an assignment drops child nodes.
    get innerHTML() {
        return this._rawHtml;
    }

    set innerHTML( value ) {
        this._rawHtml = String( value );
        this.children.length = 0;
        this.childNodes.length = 0;
    }
}

class FakeDocument {
    constructor() {
        this.body = new FakeElement( "body" );
        this.documentElement = new FakeElement( "html" );
        this.defaultView = null;
        this._idIndex = {};
        this._eventListeners = {};
        this.createElement = this.createElement.bind( this );
        this.createTextNode = this.createTextNode.bind( this );
        this.getElementById = this.getElementById.bind( this );
        this.getElementsByClassName = this.getElementsByClassName.bind( this );
        this.addEventListener = this.addEventListener.bind( this );
        this.removeEventListener = this.removeEventListener.bind( this );
    }

    createElement( tagName ) {
        return new FakeElement( tagName );
    }

    createTextNode() {
        const node = new FakeElement( "#text" );
        node.nodeType = 3;
        return node;
    }

    getElementById( id ) {
        return this._idIndex.hasOwnProperty( id ) ? this._idIndex[ id ] : null;
    }

    registerId( element ) {
        if ( element.id ) {
            this._idIndex[ element.id ] = element;
        }
    }

    getElementsByClassName( className ) {
        return createLiveCollection( this.body, ( element ) =>
            String( element.className ).split( /\s+/ ).indexOf( className ) !== -1 );
    }

    addEventListener( eventName, handler ) {
        if ( !this._eventListeners.hasOwnProperty( eventName ) ) {
            this._eventListeners[ eventName ] = [];
        }
        this._eventListeners[ eventName ].push( handler );
    }

    removeEventListener( eventName, handler ) {
        if ( this._eventListeners.hasOwnProperty( eventName ) ) {
            const index = this._eventListeners[ eventName ].indexOf( handler );
            if ( index !== -1 ) {
                this._eventListeners[ eventName ].splice( index, 1 );
            }
        }
    }
}

function createDomContext() {
    const document = new FakeDocument();
    const window = {
        navigator: { language: "en-US", userAgent: "Node" },
        innerWidth: 1920,
        innerHeight: 1080,
        pageXOffset: 0,
        pageYOffset: 0,
        addEventListener() {},
        removeEventListener() {},
        getComputedStyle: () => ( {
            getPropertyValue: () => "0px"
        } ),
        localStorage: ( () => {
            const store = {};
            return {
                setItem( key, value ) {
                    store[ key ] = String( value );
                },
                getItem( key ) {
                    return store.hasOwnProperty( key ) ? store[ key ] : null;
                },
                removeItem( key ) {
                    delete store[ key ];
                }
            };
        } )()
    };
    document.defaultView = window;

    const context = {
        console,
        Date,
        Intl,
        Math,
        JSON,
        setTimeout,
        clearTimeout,
        setInterval,
        clearInterval,
        document,
        window,
        navigator: window.navigator,
        Notification: undefined
    };

    vm.createContext( context );
    return { context, document, window };
}

function loadWithDom( options = {} ) {
    const { context, document } = createDomContext();
    const sourcePath = path.join( __dirname, "..", "src", "calendar.js" );
    let source = fs.readFileSync( sourcePath, "utf8" );

    options = Object.assign( {
        useLocalStorageForEvents: false,
        // The harness has no layout; avoid the production auto-refresh timer rebuilding views.
        autoRefreshTimerDelay: 0,
        tooltipsEnabled: false,
        eventNotificationsEnabled: false,
        popUpNotificationsEnabled: false
    }, options );

    if ( source.split( INIT_MARKER ).length !== 2 ) {
        throw new Error( "production initialization marker changed; update boundary bridge" );
    }

    source = source.replace( INIT_MARKER, [
        "        buildDefaultOptions( options || {} );",
        "        _that.__taskSupport = {",
        "            dayCandidates: function(date) { var rows=[]; getFullDayViewOrderedEvents(date,rows); return rows; },",
        "            repeatTypes: _enum_RepeatType,",
        "            showFullDayView: showFullDayView,",
        "            showFullWeekView: showFullWeekView,",
        "            buildFullMonthViewDayEvents: buildFullMonthViewDayEvents,",
        "            showOccurrenceEditingDialog: showOccurrenceEditingDialog,",
        "            occurrenceDialogEvent_OK: occurrenceDialogEvent_OK,",
        "            occurrenceDialogEvent_Reset: occurrenceDialogEvent_Reset,",
        "            getOccurrenceDialog: function() { return {",
        "                dialog: _element_Dialog_OccurrenceEditor,",
        "                from: _element_Dialog_OccurrenceEditor_FromLocal,",
        "                to: _element_Dialog_OccurrenceEditor_ToLocal,",
        "                earlier: _element_Dialog_OccurrenceEditor_FoldEarlier,",
        "                later: _element_Dialog_OccurrenceEditor_FoldLater,",
        "                reset: _element_Dialog_OccurrenceEditor_ResetButton,",
        "                eventDetails: function() { return _element_Dialog_OccurrenceEditor_EventDetails; }",
        "            }; },",
        "            getContextMenu: function() { return {",
        "                menu: _element_ContextMenu_Event,",
        "                editOccurrence: _element_ContextMenu_Event_EditOccurrence",
        "            }; },",
        "            getViewContainers: function() { return {",
        "                fullDay: _element_View_FullDay,",
        "                fullWeek: _element_View_FullWeek,",
        "                fullMonth: _element_View_FullMonth",
        "            }; }",
        "        };",
        INIT_MARKER
    ].join( "\n" ) );

    vm.runInContext( source, context, { filename: "src/calendar.js" } );
    context.__loadOptions = context.JSON.parse( JSON.stringify( options ) );
    const mount = document.createElement( "div" );
    mount.id = "calendar-mount";
    document.body.appendChild( mount );
    context.__mount = mount;
    const calendar = vm.runInContext( "new calendarJs(__mount,__loadOptions)", context );

    // Keep getElementById consistent with assigned ids (production resolves ids inside its container).
    const trackIds = ( root ) => {
        for ( const child of root.children ) {
            if ( child.id ) {
                document._idIndex[ child.id ] = child;
            }
            trackIds( child );
        }
    };
    trackIds( document.body );

    const json = ( value ) => vm.runInContext( "JSON.parse(" + JSON.stringify( JSON.stringify( value ) ) + ")", context );

    return { calendar, document, json, context, mount, destroy() { calendar.destroy(); } };
}

function findEventElements( root, seriesId, recurrenceId ) {
    return root.getElementsByClassName( "event" ).filter( ( element ) =>
        element.getAttribute( "event-series-id" ) === seriesId &&
        element.getAttribute( "event-recurrence-id" ) === recurrenceId
    );
}

// Production code runs inside a VM realm, so its error constructors are not the outer ones.
function isRangeError( error ) {
    return !!error && ( error.name === "RangeError" || isRangeError( error ) );
}

async function run( { load, check } ) {
    // The injected headless bridge loads the unchanged production file in a VM realm.
    const loadHeadless = ( options = {} ) => load( options );

    const nyZone = "America/New_York";
    const nyDailyEvent = {
        id: "ny-daily",
        title: "NY stand-up",
        from: "2025-03-08T07:30:00Z",
        to: "2025-03-08T08:00:00Z",
        repeatEvery: 1,
        recurrenceTimeZone: nyZone
    };

    // -------------------------------------------------------------------------------- expansion
    {
        const { calendar, json } = loadHeadless( { useLocalStorageForEvents: false } );
        calendar.addEvent( json( nyDailyEvent ), false, false, false );

        const occurrences = calendar.getOccurrences( "2025-03-08T00:00:00Z", "2025-03-12T00:00:00Z" );
        const keys = occurrences.map( ( occurrence ) => occurrence.recurrenceId );

        check( "expansion", keys.length === 3, "three occurrences across the four-day window" );
        check( "expansion", keys.indexOf( "2025-03-08T02:30" ) !== -1, "the original 02:30 occurrence is present on March 8" );
        check( "expansion", keys.indexOf( "2025-03-09T02:30" ) === -1, "the non-existent spring-forward 02:30 on March 9 is skipped" );
        check( "expansion", keys.indexOf( "2025-03-10T02:30" ) !== -1, "the March 10 occurrence exists" );

        const marchTen = occurrences.find( ( occurrence ) => occurrence.recurrenceId === "2025-03-10T02:30" );
        check( "expansion", marchTen.from === "2025-03-10T06:30:00.000Z", "March 10 occurrence starts at 06:30Z" );
        check( "expansion", marchTen.to === "2025-03-10T07:00:00.000Z", "March 10 occurrence keeps the 30 minute duration" );
        check( "expansion", marchTen.segments.length === 1 && marchTen.segments[ 0 ].date === "2025-03-10", "single UTC display segment" );
        check( "expansion", marchTen.segments[ 0 ].from === marchTen.from && marchTen.segments[ 0 ].to === marchTen.to, "segment endpoints stay UTC ISO strings" );

        const origin = occurrences.find( ( occurrence ) => occurrence.recurrenceId === "2025-03-08T02:30" );
        check( "expansion", origin.from === "2025-03-08T07:30:00.000Z", "the original occurrence keeps its absolute start instant" );

        // Fall-back fold: 2025-11-02 01:30 America/New_York.
        const fallEvent = {
            id: "ny-fall",
            title: "Fall meeting",
            from: "2025-11-02T05:30:00Z",
            to: "2025-11-02T06:15:00Z",
            repeatEvery: 1,
            recurrenceTimeZone: nyZone,
            recurrenceFold: "earlier"
        };
        calendar.addEvent( json( fallEvent ), false, false, false );

        const fallEarlier = calendar.getOccurrences( "2025-11-02T00:00:00Z", "2025-11-03T00:00:00Z" )
            .find( ( occurrence ) => occurrence.seriesId === "ny-fall" );
        check( "expansion", fallEarlier.from === "2025-11-02T05:30:00.000Z", "earlier fold resolves 01:30 to 05:30Z" );
        check( "expansion", fallEarlier.to === "2025-11-02T06:15:00.000Z", "45 minute duration is added to the earlier instant" );

        const { calendar: laterCalendar, json: laterJson } = loadHeadless( { useLocalStorageForEvents: false } );
        laterCalendar.addEvent( laterJson( Object.assign( {}, fallEvent, { recurrenceFold: "later" } ) ), false, false, false );
        const fallLater = laterCalendar.getOccurrences( "2025-11-02T00:00:00Z", "2025-11-03T00:00:00Z" )
            .find( ( occurrence ) => occurrence.seriesId === "ny-fall" );
        check( "expansion", fallLater.from === "2025-11-02T06:30:00.000Z", "later fold resolves the repeated 01:30 to 06:30Z" );
        check( "expansion", fallLater.to === "2025-11-02T07:15:00.000Z", "later fold duration is measured from the later instant" );

        // Weekly repeats: every week and every two weeks.
        const weeklyEvent = {
            id: "ny-weekly",
            title: "Weekly",
            from: "2025-03-07T05:00:00Z",
            to: "2025-03-07T05:30:00Z",
            repeatEvery: 2,
            recurrenceTimeZone: nyZone
        };
        calendar.addEvent( json( weeklyEvent ), false, false, false );
        const weeklyKeys = calendar.getOccurrences( "2025-03-07T00:00:00Z", "2025-03-25T00:00:00Z" )
            .filter( ( occurrence ) => occurrence.seriesId === "ny-weekly" )
            .map( ( occurrence ) => occurrence.recurrenceId );
        check( "expansion", JSON.stringify( weeklyKeys ) === JSON.stringify( [ "2025-03-07T00:00", "2025-03-14T00:00", "2025-03-21T00:00" ] ), "weekly series steps seven local days" );

        const twoWeeklyEvent = Object.assign( {}, weeklyEvent, { id: "ny-two-weekly", repeatEvery: 3 } );
        calendar.addEvent( json( twoWeeklyEvent ), false, false, false );
        const twoWeeklyKeys = calendar.getOccurrences( "2025-03-07T00:00:00Z", "2025-03-28T00:00:00Z" )
            .filter( ( occurrence ) => occurrence.seriesId === "ny-two-weekly" )
            .map( ( occurrence ) => occurrence.recurrenceId );
        check( "expansion", JSON.stringify( twoWeeklyKeys ) === JSON.stringify( [ "2025-03-07T00:00", "2025-03-21T00:00" ] ), "every-2-weeks series steps fourteen local days" );

        // Range validation.
        let rangeErrorCount = 0;
        try { calendar.getOccurrences( "2025-03-10T08:00:00Z", "2025-03-10T06:00:00Z" ); } catch ( error ) { rangeErrorCount += isRangeError( error ) ? 1 : 0; }
        try { calendar.getOccurrences( "2025-03-10T06:00:00Z", "2025-03-10T06:00:00Z" ); } catch ( error ) { rangeErrorCount += isRangeError( error ) ? 1 : 0; }
        try { calendar.getOccurrences( "2025-03-10", "2025-03-11T00:00:00Z" ); } catch ( error ) { rangeErrorCount += isRangeError( error ) ? 1 : 0; }
        check( "expansion", rangeErrorCount === 3, "reversed, empty and non-Z ranges all throw RangeError" );

        // Half-open boundary: 06:30-07:00 occurrence against a window starting at 07:00.
        const touching = calendar.getOccurrences( "2025-03-10T07:00:00Z", "2025-03-10T08:00:00Z" )
            .filter( ( occurrence ) => occurrence.recurrenceId === "2025-03-10T02:30" );
        check( "expansion", touching.length === 0, "an occurrence ending exactly on the window start is excluded" );

        // Partial overlap returns the full, untruncated occurrence.
        const partial = calendar.getOccurrences( "2025-03-10T06:45:00Z", "2025-03-10T06:46:00Z" )
            .find( ( occurrence ) => occurrence.recurrenceId === "2025-03-10T02:30" );
        check( "expansion", partial.from === "2025-03-10T06:30:00.000Z" && partial.to === "2025-03-10T07:00:00.000Z", "partial overlap returns the complete occurrence" );
        check( "expansion", partial.segments[ 0 ].from === "2025-03-10T06:30:00.000Z" && partial.segments[ 0 ].to === "2025-03-10T07:00:00.000Z", "segments are not clipped to the query window" );

        // Sorting: by from, then seriesId, then recurrenceId.
        const sorted = calendar.getOccurrences( "2025-03-08T00:00:00Z", "2025-03-12T00:00:00Z" );
        let sortedCorrectly = true;
        for ( let index = 1; index < sorted.length; index++ ) {
            const previous = sorted[ index - 1 ];
            const current = sorted[ index ];
            const previousKey = previous.from + "|" + previous.seriesId + "|" + previous.recurrenceId;
            const currentKey = current.from + "|" + current.seriesId + "|" + current.recurrenceId;
            if ( previousKey > currentKey ) {
                sortedCorrectly = false;
            }
        }
        check( "expansion", sortedCorrectly, "results are ordered by from, seriesId and recurrenceId" );
    }

    // ------------------------------------------------------------------------------- exceptions
    {
        const { calendar, json } = loadHeadless( { useLocalStorageForEvents: false } );
        calendar.addEvent( json( nyDailyEvent ), false, false, false );

        const edited = calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", {
            fromLocal: "2025-03-10T03:00",
            toLocal: "2025-03-10T03:45"
        } );
        check( "exceptions", edited === true, "editing the original occurrence returns true" );

        const movedWindow = calendar.getOccurrences( "2025-03-10T06:00:00Z", "2025-03-10T08:00:00Z" );
        check( "exceptions", movedWindow.length === 2, "the March 10 window holds the regular occurrence plus the moved one" );

        const moved = movedWindow.find( ( occurrence ) => occurrence.recurrenceId === "2025-03-08T02:30" );
        const regular = movedWindow.find( ( occurrence ) => occurrence.recurrenceId === "2025-03-10T02:30" );
        check( "exceptions", moved.from === "2025-03-10T07:00:00.000Z" && moved.to === "2025-03-10T07:45:00.000Z", "moved occurrence lands at 07:00Z-07:45Z" );
        check( "exceptions", regular.from === "2025-03-10T06:30:00.000Z", "the regular March 10 occurrence is unchanged" );
        check( "exceptions", moved.recurrenceId === "2025-03-08T02:30", "the moved occurrence keeps its original recurrence key" );

        const originWindow = calendar.getOccurrences( "2025-03-08T00:00:00Z", "2025-03-09T00:00:00Z" );
        check( "exceptions", originWindow.length === 0, "the original March 8 window no longer contains the moved occurrence" );

        const reset = calendar.resetOccurrence( "ny-daily", "2025-03-08T02:30" );
        check( "exceptions", reset === true, "resetting an existing exception returns true" );
        const restoredWindow = calendar.getOccurrences( "2025-03-08T00:00:00Z", "2025-03-09T00:00:00Z" );
        check( "exceptions", restoredWindow.length === 1 && restoredWindow[ 0 ].from === "2025-03-08T07:30:00.000Z", "reset restores the original March 8 occurrence" );
        check( "exceptions", calendar.resetOccurrence( "ny-daily", "2025-03-08T02:30" ) === false, "resetting a key without an exception returns false" );

        check( "exceptions", calendar.editOccurrence( "missing-series", "2025-03-08T02:30", { fromLocal: "2025-03-10T03:00", toLocal: "2025-03-10T03:45" } ) === false, "unknown series returns false" );
        check( "exceptions", calendar.editOccurrence( "ny-daily", "2025-03-08T03:30", { fromLocal: "2025-03-10T03:00", toLocal: "2025-03-10T03:45" } ) === false, "a key off the daily sequence returns false" );

        // A legal spring-skip key can itself be rescheduled to an existing local time.
        check( "exceptions", calendar.editOccurrence( "ny-daily", "2025-03-09T02:30", { fromLocal: "2025-03-09T09:00", toLocal: "2025-03-09T09:30" } ) === true, "the skipped March 9 key is editable" );
        const skippedEdit = calendar.getOccurrences( "2025-03-09T00:00:00Z", "2025-03-10T00:00:00Z" )
            .find( ( occurrence ) => occurrence.recurrenceId === "2025-03-09T02:30" );
        check( "exceptions", skippedEdit.from === "2025-03-09T13:00:00.000Z", "the skipped key now resolves to the chosen existing local time" );
        calendar.resetOccurrence( "ny-daily", "2025-03-09T02:30" );

        // Re-editing overwrites the previous exception for the same key.
        calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", { fromLocal: "2025-03-11T10:00", toLocal: "2025-03-11T10:20" } );
        calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", { fromLocal: "2025-03-11T11:00", toLocal: "2025-03-11T11:20" } );
        const overwritten = calendar.getOccurrences( "2025-03-11T00:00:00Z", "2025-03-12T00:00:00Z" )
            .filter( ( occurrence ) => occurrence.recurrenceId === "2025-03-08T02:30" );
        check( "exceptions", overwritten.length === 1 && overwritten[ 0 ].from === "2025-03-11T15:00:00.000Z", "a second edit overwrites the earlier exception for the same key" );
        calendar.resetOccurrence( "ny-daily", "2025-03-08T02:30" );

        // Two different keys rescheduled onto the same instant both come back.
        calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", { fromLocal: "2025-03-12T02:30", toLocal: "2025-03-12T03:00" } );
        const sameInstant = calendar.getOccurrences( "2025-03-12T00:00:00Z", "2025-03-13T00:00:00Z" );
        check( "exceptions", sameInstant.length === 2, "two keys moved to the same instant return two occurrences" );
        check( "exceptions", sameInstant[ 0 ].from === sameInstant[ 1 ].from && sameInstant[ 0 ].recurrenceId !== sameInstant[ 1 ].recurrenceId, "the coincident occurrences keep distinct recurrence keys" );
        calendar.resetOccurrence( "ny-daily", "2025-03-08T02:30" );

        // Local validation.
        const expectRangeError = ( label, action ) => {
            let threw = false;
            try { action(); } catch ( error ) { threw = isRangeError( error ); }
            check( "exceptions", threw, label );
        };
        expectRangeError( "a non-existent spring local time is rejected", () => calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", { fromLocal: "2025-03-09T02:30", toLocal: "2025-03-09T03:00" } ) );
        expectRangeError( "end not later than start is rejected", () => calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", { fromLocal: "2025-03-10T03:45", toLocal: "2025-03-10T03:00" } ) );
        expectRangeError( "malformed local date is rejected", () => calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", { fromLocal: "10/03/2025 03:00", toLocal: "2025-03-10T03:45" } ) );
        expectRangeError( "impossible calendar date is rejected", () => calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", { fromLocal: "2025-02-30T03:00", toLocal: "2025-03-10T03:45" } ) );

        // Fold-aware local edit across the fall-back: 01:30-02:15 is 105 minutes earlier, 45 later.
        calendar.addEvent( json( {
            id: "ny-fall-edit",
            from: "2025-11-02T05:30:00Z",
            to: "2025-11-02T06:15:00Z",
            repeatEvery: 1,
            recurrenceTimeZone: nyZone
        } ), false, false, false );
        calendar.editOccurrence( "ny-fall-edit", "2025-11-02T01:30", { fromLocal: "2025-11-02T01:30", toLocal: "2025-11-02T02:15", fold: "earlier" } );
        const earlierEdit = calendar.getOccurrences( "2025-11-02T00:00:00Z", "2025-11-03T00:00:00Z" )
            .find( ( occurrence ) => occurrence.seriesId === "ny-fall-edit" );
        check( "exceptions", earlierEdit.from === "2025-11-02T05:30:00.000Z" && earlierEdit.to === "2025-11-02T07:15:00.000Z", "earlier fold edit spans the real 105 minute interval" );

        calendar.resetOccurrence( "ny-fall-edit", "2025-11-02T01:30" );
        calendar.editOccurrence( "ny-fall-edit", "2025-11-02T01:30", { fromLocal: "2025-11-02T01:30", toLocal: "2025-11-02T02:15", fold: "later" } );
        const laterEdit = calendar.getOccurrences( "2025-11-02T00:00:00Z", "2025-11-03T00:00:00Z" )
            .find( ( occurrence ) => occurrence.seriesId === "ny-fall-edit" );
        check( "exceptions", laterEdit.from === "2025-11-02T06:30:00.000Z" && laterEdit.to === "2025-11-02T07:15:00.000Z", "later fold edit spans the real 45 minute interval" );
    }

    // -------------------------------------------------------------------------------- projection
    {
        const { calendar, json } = loadHeadless( { useLocalStorageForEvents: false, displayTimeZone: "UTC" } );
        check( "projection", calendar.getDisplayTimeZone() === "UTC", "the display time zone option is honored" );

        // 23:00-01:00 NY local, crosses the display midnight.
        calendar.addEvent( json( {
            id: "night-owl",
            from: "2025-03-11T03:00:00Z",
            to: "2025-03-11T05:00:00Z",
            repeatEvery: 1,
            recurrenceTimeZone: nyZone
        } ), false, false, false );

        const utcView = calendar.getOccurrences( "2025-03-10T00:00:00Z", "2025-03-13T00:00:00Z" )
            .find( ( occurrence ) => occurrence.recurrenceId === "2025-03-10T23:00" );
        check( "projection", utcView.segments.length === 1 && utcView.segments[ 0 ].date === "2025-03-11", "UTC display assigns the whole event to the UTC day" );

        calendar.setDisplayTimeZone( nyZone );
        check( "projection", calendar.getDisplayTimeZone() === nyZone, "setDisplayTimeZone switches the display zone" );

        const nyView = calendar.getOccurrences( "2025-03-10T00:00:00Z", "2025-03-13T00:00:00Z" )
            .find( ( occurrence ) => occurrence.recurrenceId === "2025-03-10T23:00" );
        check( "projection", nyView.segments.length === 2, "the occurrence is split across two NY days" );
        check( "projection", nyView.segments[ 0 ].date === "2025-03-10" && nyView.segments[ 1 ].date === "2025-03-11", "segment dates follow NY midnights" );
        check( "projection", nyView.segments[ 0 ].from === "2025-03-11T03:00:00.000Z" && nyView.segments[ 0 ].to === "2025-03-11T04:00:00.000Z", "the first segment ends at the NY midnight instant" );
        check( "projection", nyView.segments[ 1 ].from === "2025-03-11T04:00:00.000Z" && nyView.segments[ 1 ].to === "2025-03-11T05:00:00.000Z", "the second segment starts at the NY midnight instant" );
        check( "projection", nyView.from === utcView.from && nyView.to === utcView.to && nyView.recurrenceId === utcView.recurrenceId, "switching display zone never changes instants or the recurrence key" );

        // Invalid IANA names throw and preserve the previous state.
        let invalidThrew = false;
        try { calendar.setDisplayTimeZone( "Not/AZone" ); } catch ( error ) { invalidThrew = isRangeError( error ); }
        check( "projection", invalidThrew && calendar.getDisplayTimeZone() === nyZone, "an invalid display zone throws RangeError and keeps the previous zone" );

        // Option-time invalid zone also throws.
        let optionThrew = false;
        try { loadHeadless( { useLocalStorageForEvents: false, displayTimeZone: "Mars/Olympus" } ); } catch ( error ) { optionThrew = isRangeError( error ); }
        check( "projection", optionThrew, "an invalid displayTimeZone option throws at construction" );

        // Eligibility rejection matrix (realm arrays via json so instanceof Array holds).
        const baseEligible = {
            id: "guarded",
            from: "2025-03-08T07:30:00Z",
            to: "2025-03-08T08:00:00Z",
            repeatEvery: 1,
            recurrenceTimeZone: nyZone
        };
        const expectRejected = ( label, event ) => {
            const probe = loadHeadless( { useLocalStorageForEvents: false } );
            let threw = false;
            try { probe.calendar.addEvent( probe.json( event ), false, false, false ); } catch ( error ) { threw = isRangeError( error ); }
            check( "projection", threw, label );
        };
        expectRejected( "all-day events cannot enable zoned recurrence", Object.assign( {}, baseEligible, { isAllDay: true } ) );
        expectRejected( "repeatEnds is rejected", Object.assign( {}, baseEligible, { repeatEnds: "2025-12-31T00:00:00Z" } ) );
        expectRejected( "repeatEveryExcludeDays is rejected", Object.assign( {}, baseEligible, { repeatEveryExcludeDays: [ 1 ] } ) );
        expectRejected( "seriesIgnoreDates is rejected", Object.assign( {}, baseEligible, { seriesIgnoreDates: [ "01/01/2026" ] } ) );
        expectRejected( "monthly repeats are rejected", Object.assign( {}, baseEligible, { repeatEvery: 4 } ) );
        expectRejected( "custom repeats are rejected", Object.assign( {}, baseEligible, { repeatEvery: 6, repeatEveryCustomType: 1, repeatEveryCustomValue: 1 } ) );
        expectRejected( "invalid IANA series zone is rejected", Object.assign( {}, baseEligible, { recurrenceTimeZone: "Mars/Olympus" } ) );
        expectRejected( "invalid fold value is rejected", Object.assign( {}, baseEligible, { recurrenceFold: "sideways" } ) );

        // Legacy events keep the original behavior and never appear in getOccurrences.
        const legacy = loadHeadless( { useLocalStorageForEvents: false } );
        legacy.calendar.addEvent( legacy.json( {
            id: "legacy",
            from: "2025-03-08T10:00:00Z",
            to: "2025-03-08T10:30:00Z",
            repeatEvery: 1
        } ), false, false, false );
        check( "projection", legacy.calendar.getOccurrences( "2025-03-08T00:00:00Z", "2025-03-12T00:00:00Z" ).length === 0, "legacy series without recurrenceTimeZone are excluded from zoned queries" );
    }

    // ------------------------------------------------------------------------------------- views
    {
        const harness = loadWithDom( { useLocalStorageForEvents: false, displayTimeZone: "UTC" } );
        const calendar = harness.calendar;
        const document = harness.document;

        calendar.addEvent( harness.json( nyDailyEvent ), false, false, false );

        // The real day-view candidate collector now returns zoned occurrence pseudo-events.
        const dayCandidates = calendar.__taskSupport.dayCandidates( new Date( "2025-03-10T12:00:00Z" ) );
        const dayOccurrence = dayCandidates.find( ( candidate ) => candidate.isZonedOccurrence && candidate.recurrenceId === "2025-03-10T02:30" );
        check( "views", !!dayOccurrence, "the production day-view collector surfaces the zoned occurrence" );
        check( "views", dayOccurrence.seriesId === "ny-daily" && dayOccurrence.segmentDate === "2025-03-10", "the day candidate carries series id, recurrence id and segment date" );
        check( "views", dayOccurrence.from.toISOString() === "2025-03-10T06:30:00.000Z", "the day candidate carries absolute segment instants" );

        // Render the real full day view and inspect the production DOM elements.
        calendar.__taskSupport.showFullDayView( new Date( "2025-03-10T12:00:00Z" ) );
        let dayElements = findEventElements( calendar.__taskSupport.getViewContainers().fullDay, "ny-daily", "2025-03-10T02:30" );
        check( "views", dayElements.length === 1, "the full day view renders one element for the occurrence" );
        check( "views", dayElements[ 0 ].getAttribute( "event-id" ) === "ny-daily", "the rendered element still carries the series event id" );
        check( "views", dayElements[ 0 ].style.top.indexOf( "px" ) !== -1 && dayElements[ 0 ].style.height.indexOf( "px" ) !== -1, "the day view positions the occurrence with display-zone minute geometry" );

        // Open the occurrence editor through the rendered element double-click path.
        dayElements[ 0 ].dispatchEvent( { type: "dblclick", preventDefault() {}, stopPropagation() {} } );
        const dialog = calendar.__taskSupport.getOccurrenceDialog();
        check( "views", dialog.dialog.style.display === "block", "double-clicking an occurrence opens the occurrence editor" );
        check( "views", !!dialog.eventDetails() && dialog.eventDetails().recurrenceId === "2025-03-10T02:30", "the editor is bound to the clicked occurrence identity" );
        check( "views", dialog.from.value === "2025-03-10T02:30" && dialog.to.value === "2025-03-10T03:00", "the editor shows series-zone local start and end times" );

        // Submit an edit through the production dialog OK handler.
        dialog.from.value = "2025-03-10T04:00";
        dialog.to.value = "2025-03-10T04:20";
        calendar.__taskSupport.occurrenceDialogEvent_OK();
        const afterEdit = calendar.getOccurrences( "2025-03-10T00:00:00Z", "2025-03-11T00:00:00Z" )
            .find( ( occurrence ) => occurrence.recurrenceId === "2025-03-10T02:30" );
        check( "views", afterEdit.from === "2025-03-10T08:00:00.000Z" && afterEdit.to === "2025-03-10T08:20:00.000Z", "the dialog OK handler reschedules only this occurrence via editOccurrence" );

        // Reset through the production dialog reset handler.
        dayElements = findEventElements( calendar.__taskSupport.getViewContainers().fullDay, "ny-daily", "2025-03-10T02:30" );
        dayElements[ 0 ].dispatchEvent( { type: "dblclick", preventDefault() {}, stopPropagation() {} } );
        check( "views", calendar.__taskSupport.getOccurrenceDialog().reset.style.display !== "none", "the reset button is offered while an exception exists" );
        calendar.__taskSupport.occurrenceDialogEvent_Reset();
        const afterReset = calendar.getOccurrences( "2025-03-10T00:00:00Z", "2025-03-11T00:00:00Z" )
            .find( ( occurrence ) => occurrence.recurrenceId === "2025-03-10T02:30" );
        check( "views", afterReset.from === "2025-03-10T06:30:00.000Z", "the dialog reset handler restores the series occurrence via resetOccurrence" );

        // Context menu exposes the "this occurrence only" entry.
        dayElements = findEventElements( calendar.__taskSupport.getViewContainers().fullDay, "ny-daily", "2025-03-10T02:30" );
        dayElements[ 0 ].dispatchEvent( { type: "contextmenu", preventDefault() {}, stopPropagation() {}, pageX: 10, pageY: 10 } );
        const contextMenu = calendar.__taskSupport.getContextMenu();
        check( "views", contextMenu.editOccurrence.style.display === "block", "the event context menu shows the single-occurrence edit entry" );
        contextMenu.editOccurrence.click();
        check( "views", calendar.__taskSupport.getOccurrenceDialog().dialog.style.display === "block", "the context menu entry opens the occurrence editor" );

        // The real full week view renders the occurrence in the weekday column.
        calendar.__taskSupport.showFullWeekView( new Date( "2025-03-10T12:00:00Z" ) );
        const weekElements = findEventElements( calendar.__taskSupport.getViewContainers().fullWeek, "ny-daily", "2025-03-10T02:30" );
        check( "views", weekElements.length >= 1, "the full week view renders the occurrence" );

        // Cross-midnight occurrence: every segment in every view points at the same identity.
        calendar.addEvent( harness.json( {
            id: "night-owl",
            from: "2025-03-11T03:00:00Z",
            to: "2025-03-11T05:00:00Z",
            repeatEvery: 1,
            recurrenceTimeZone: nyZone
        } ), false, false, false );
        calendar.setDisplayTimeZone( nyZone );
        calendar.__taskSupport.showFullWeekView( new Date( "2025-03-10T12:00:00Z" ) );
        const nightSegments = findEventElements( calendar.__taskSupport.getViewContainers().fullWeek, "night-owl", "2025-03-10T23:00" );
        check( "views", nightSegments.length === 2, "the week view renders one element per cross-midnight segment" );
        check( "views", nightSegments.every( ( element ) => element.getAttribute( "event-recurrence-id" ) === "2025-03-10T23:00" ), "every cross-day segment points at the same occurrence identity" );

        // Month view renders through the same occurrence result set. Navigate to the March 2025 grid.
        calendar.setCurrentDisplayDate( new Date( "2025-03-01T00:00:00Z" ) );
        calendar.__taskSupport.buildFullMonthViewDayEvents();
        const monthElements = findEventElements( calendar.__taskSupport.getViewContainers().fullMonth, "ny-daily", "2025-03-10T02:30" );
        check( "views", monthElements.length >= 1, "the month view renders the zoned occurrence" );
        check( "views", monthElements.every( ( element ) => element.getAttribute( "event-series-id" ) === "ny-daily" ), "the month occurrence element carries the series identity" );

        // Switching the display zone refreshes the open view without mutating exception instants.
        calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", { fromLocal: "2025-03-10T03:00", toLocal: "2025-03-10T03:45" } );
        const beforeSwitch = calendar.getEvent( "ny-daily" ).recurrenceExceptions[ "2025-03-08T02:30" ];
        calendar.setDisplayTimeZone( "UTC" );
        calendar.__taskSupport.showFullDayView( new Date( "2025-03-10T12:00:00Z" ) );
        const afterSwitch = calendar.getEvent( "ny-daily" ).recurrenceExceptions[ "2025-03-08T02:30" ];
        check( "views", JSON.stringify( beforeSwitch ) === JSON.stringify( afterSwitch ), "changing display zone leaves stored exceptions untouched" );
        const movedStillThere = calendar.getOccurrences( "2025-03-10T06:00:00Z", "2025-03-10T08:00:00Z" )
            .find( ( occurrence ) => occurrence.recurrenceId === "2025-03-08T02:30" );
        check( "views", movedStillThere.from === "2025-03-10T07:00:00.000Z", "the moved exception still resolves to the same UTC instant after a display-zone refresh" );
    }

    // --------------------------------------------------------------------------- json round trip
    {
        const source = loadHeadless( { useLocalStorageForEvents: false } );
        source.calendar.addEvent( source.json( nyDailyEvent ), false, false, false );
        source.calendar.editOccurrence( "ny-daily", "2025-03-08T02:30", { fromLocal: "2025-03-10T03:00", toLocal: "2025-03-10T03:45" } );

        const exported = JSON.parse( JSON.stringify( source.calendar.getEvents() ) );
        const target = loadHeadless( { useLocalStorageForEvents: false } );
        target.calendar.addEvents( target.json( exported ), false, false, false );

        const imported = target.calendar.getOccurrences( "2025-03-10T06:00:00Z", "2025-03-10T08:00:00Z" );
        check( "views", imported.length === 2, "JSON export/import preserves the exception relationship" );
        const importedMoved = imported.find( ( occurrence ) => occurrence.recurrenceId === "2025-03-08T02:30" );
        check( "views", importedMoved.from === "2025-03-10T07:00:00.000Z" && importedMoved.to === "2025-03-10T07:45:00.000Z", "imported exceptions resolve to identical UTC instants" );

        // Editing the imported copy must not touch the original calendar.
        target.calendar.resetOccurrence( "ny-daily", "2025-03-08T02:30" );
        check( "views", Object.keys( source.calendar.getEvent( "ny-daily" ).recurrenceExceptions ).length === 1, "edits in the imported calendar do not affect the source calendar" );
        const sourceStillMoved = source.calendar.getOccurrences( "2025-03-10T06:00:00Z", "2025-03-10T08:00:00Z" )
            .find( ( occurrence ) => occurrence.recurrenceId === "2025-03-08T02:30" );
        check( "views", sourceStillMoved.from === "2025-03-10T07:00:00.000Z", "the source calendar keeps its own exception after the copy is reset" );
    }
}

module.exports = { run, loadWithDom };
