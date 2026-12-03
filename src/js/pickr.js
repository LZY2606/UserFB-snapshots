import * as _ from './utils/utils';
import {parseToHSVA} from './utils/color';
import {HSVaColor} from './utils/hsvacolor';
import Moveable from './libs/moveable';
import Selectable from './libs/selectable';
import buildPickr from './template';
import {createPopper} from 'nanopop';

export default class Pickr {

    // Expose pickr utils
    static utils = _;

    // Assign version and export
    static version = VERSION;

    // Default strings
    static I18N_DEFAULTS = {

        // Strings visible in the UI
        'ui:dialog': 'color picker dialog',
        'btn:toggle': 'toggle color picker dialog',
        'btn:swatch': 'color swatch',
        'btn:last-color': 'use previous color',
        'btn:save': 'Save',
        'btn:cancel': 'Cancel',
        'btn:clear': 'Clear',

        // Strings used for aria-labels
        'aria:btn:save': 'save and close',
        'aria:btn:cancel': 'cancel and close',
        'aria:btn:clear': 'clear and close',
        'aria:input': 'color input field',
        'aria:palette': 'color selection area',
        'aria:hue': 'hue selection slider',
        'aria:opacity': 'selection slider'
    };

    // Default options
    static DEFAULT_OPTIONS = {
        appClass: null,
        theme: 'classic',
        useAsButton: false,
        padding: 8,
        disabled: false,
        comparison: true,
        closeOnScroll: false,
        outputPrecision: 0,
        lockOpacity: false,

        // When enabled, opening the picker starts an explicit edit-session:
        // every control edits a single draft which only gets committed via
        // Save, while Cancel restores the value present when the panel opened.
        draft: false,
        autoReposition: true,
        container: 'body',

        components: {
            interaction: {}
        },

        i18n: {},
        swatches: null,
        inline: false,
        sliders: null,

        default: '#42445a',
        defaultRepresentation: null,
        position: 'bottom-middle',
        adjustableNumbers: true,
        showAlways: false,

        closeWithKey: 'Escape'
    };

    // Will be used to prevent specific actions during initialization
    _initializingActive = true;

    // If the current color value should be recalculated
    _recalc = true;

    // Positioning engine and DOM-Tree
    _nanopop = null;
    _root = null;

    // Current and last color for comparison
    _color = HSVaColor();
    _lastColor = HSVaColor();
    _swatchColors = [];

    // Draft-mode edit-session state.
    // _draftActive marks an open session, _draftBaseline is the committed
    // value the panel opened with (a HSVaColor or null if the color was
    // cleared) and which Cancel restores.
    _draftActive = false;
    _draftBaseline = null;

    // Whether the draft currently represents a pending "clear" instead of a
    // color. The working color is kept around so sliders stay usable, but
    // Save will commit null until a color is edited again.
    _draftCleared = false;

    // Text typed into the input field which could not be parsed to a color.
    // As long as it is set the text stays untouched and sliders, preview and
    // the committed value keep working with the last valid color.
    _invalidInput = null;

    // Animation frame used for setup.
    // Will be cancelled in case of destruction.
    _setupAnimationFrame = null;

    // UI Components
    _components = null;

    // Evenlistener name: [callbacks]
    _eventBindings = [];
    _eventListener = {
        init: [],
        save: [],
        hide: [],
        show: [],
        clear: [],
        change: [],
        changestop: [],
        cancel: [],
        swatchselect: []
    };

    constructor(opt) {

        // Assign default values
        this.options = opt = Object.assign({...Pickr.DEFAULT_OPTIONS}, opt);

        const {swatches, components, theme, sliders, lockOpacity, padding} = opt;

        if (['nano', 'monolith'].includes(theme) && !sliders) {
            opt.sliders = 'h';
        }

        // Check interaction section
        if (!components.interaction) {
            components.interaction = {};
        }

        // Overwrite palette if preview, opacity or hue are true
        const {preview, opacity, hue, palette} = components;
        components.opacity = (!lockOpacity && opacity);
        components.palette = palette || preview || opacity || hue;

        // Initialize picker
        this._preBuild();
        this._buildComponents();
        this._bindEvents();
        this._finalBuild();

        // Append pre-defined swatch colors
        if (swatches && swatches.length) {
            swatches.forEach(color => this.addSwatch(color));
        }

        // Initialize positioning engine
        const {button, app} = this._root;
        this._nanopop = createPopper(button, app, {
            margin: padding
        });

        // Initialize accessibility
        button.setAttribute('role', 'button');
        button.setAttribute('aria-label', this._t('btn:toggle'));

        // Initialization is finished, pickr is visible and ready for usage
        const that = this;
        this._setupAnimationFrame = requestAnimationFrame((function cb() {

            // TODO: Performance issue due to high call-rate?
            if (!app.offsetWidth) {
                return (that._setupAnimationFrame = requestAnimationFrame(cb));
            }

            // Apply default color, or the color set via setColor before initialization finished
            that.setColor(opt.default);
            that._rePositioningPicker();

            // Initialize color representation
            if (opt.defaultRepresentation) {
                that._representation = opt.defaultRepresentation;
                that.setColorRepresentation(that._representation);
            }

            // Show pickr if locked
            if (opt.showAlways) {
                that.show();
            }

            // Initialization is done - pickr is usable, fire init event
            that._initializingActive = false;
            that._emit('init');
        }));
    }

    // Create instance via method
    static create = options => new Pickr(options);

    // Does only the absolutely basic thing to initialize the components
    _preBuild() {
        const {options} = this;

        // Resolve elements
        for (const type of ['el', 'container']) {
            options[type] = _.resolveElement(options[type]);
        }

        // Create element and append it to body to
        // Prevent initialization errors
        this._root = buildPickr(this);

        // Check if a custom button is used
        if (options.useAsButton) {
            this._root.button = options.el; // Replace button with customized button
        }

        options.container.appendChild(this._root.root);
    }

    _finalBuild() {
        const opt = this.options;
        const root = this._root;

        // Remove from body
        opt.container.removeChild(root.root);

        if (opt.inline) {
            const parent = opt.el.parentElement;

            if (opt.el.nextSibling) {
                parent.insertBefore(root.app, opt.el.nextSibling);
            } else {
                parent.appendChild(root.app);
            }
        } else {
            opt.container.appendChild(root.app);
        }

        // Don't replace the element if a custom button is used
        if (!opt.useAsButton) {

            // Replace element with actual color-picker
            opt.el.parentNode.replaceChild(root.root, opt.el);
        } else if (opt.inline) {
            opt.el.remove();
        }

        // Check if it should be immediately disabled
        if (opt.disabled) {
            this.disable();
        }

        // Check if color comparison is disabled, if yes - remove transitions so everything keeps smoothly
        if (!opt.comparison) {
            root.button.style.transition = 'none';

            if (!opt.useAsButton) {
                root.preview.lastColor.style.transition = 'none';
            }
        }

        this.hide();
    }

    _buildComponents() {

        // Instance reference
        const inst = this;
        const cs = this.options.components;
        const sliders = (inst.options.sliders || 'v').repeat(2);
        const [so, sh] = sliders.match(/^[vh]+$/g) ? sliders : [];

        // Re-assign if null
        const getColor = () =>
            this._color || (this._color = this._lastColor.clone());

        const components = {

            palette: Moveable({
                element: inst._root.palette.picker,
                wrapper: inst._root.palette.palette,

                onstop: () => inst._emit('changestop', 'slider', inst),
                onchange(x, y) {
                    if (!cs.palette) {
                        return;
                    }

                    const color = getColor();
                    const {_root, options} = inst;
                    const {lastColor, currentColor} = _root.preview;

                    // Update the input field only if the user is currently not typing
                    if (inst._recalc) {

                        // Calculate saturation based on the position
                        color.s = x * 100;

                        // Calculate the value
                        color.v = 100 - y * 100;

                        // Prevent falling under zero
                        color.v < 0 ? color.v = 0 : 0;
                        inst._updateOutput('slider');
                    }

                    // Set picker and gradient color
                    const cssRGBaString = color.toRGBA().toString(0);
                    this.element.style.background = cssRGBaString;
                    this.wrapper.style.background = `
                        linear-gradient(to top, rgba(0, 0, 0, ${color.a}), transparent),
                        linear-gradient(to left, hsla(${color.h}, 100%, 50%, ${color.a}), rgba(255, 255, 255, ${color.a}))
                    `;

                    // Check if color is locked
                    if (!options.comparison && !inst._draftActive) {
                        _root.button.style.setProperty('--pcr-color', cssRGBaString);

                        // If the user changes the color, remove the cleared icon
                        _root.button.classList.remove('clear');
                    } else if (!options.useAsButton && !inst._lastColor && !inst._draftActive) {

                        // Apply color to both the last and current color since the current state is cleared
                        lastColor.style.setProperty('--pcr-color', cssRGBaString);
                    }

                    // Check if there's a swatch which color matches the current one
                    const hexa = color.toHEXA().toString();
                    for (const {el, color} of inst._swatchColors) {
                        el.classList[hexa === color.toHEXA().toString() ? 'add' : 'remove']('pcr-active');
                    }

                    // Change current color. In a draft-session the preview is
                    // driven by the draft state so a pending clear stays visible
                    if (inst._draftActive) {
                        inst._refreshDraftPreview();
                    } else {
                        currentColor.style.setProperty('--pcr-color', cssRGBaString);
                    }
                }
            }),

            hue: Moveable({
                lock: sh === 'v' ? 'h' : 'v',
                element: inst._root.hue.picker,
                wrapper: inst._root.hue.slider,

                onstop: () => inst._emit('changestop', 'slider', inst),
                onchange(v) {
                    if (!cs.hue || !cs.palette) {
                        return;
                    }

                    const color = getColor();

                    // Calculate hue
                    if (inst._recalc) {
                        color.h = v * 360;
                    }

                    // Update color
                    this.element.style.backgroundColor = `hsl(${color.h}, 100%, 50%)`;
                    components.palette.trigger();
                }
            }),

            opacity: Moveable({
                lock: so === 'v' ? 'h' : 'v',
                element: inst._root.opacity.picker,
                wrapper: inst._root.opacity.slider,

                onstop: () => inst._emit('changestop', 'slider', inst),
                onchange(v) {
                    if (!cs.opacity || !cs.palette) {
                        return;
                    }

                    const color = getColor();

                    // Calculate opacity
                    if (inst._recalc) {
                        color.a = Math.round(v * 1e2) / 100;
                    }

                    // Update color
                    this.element.style.background = `rgba(0, 0, 0, ${color.a})`;
                    components.palette.trigger();
                }
            }),

            selectable: Selectable({
                elements: inst._root.interaction.options,
                className: 'active',

                onchange(e) {
                    inst._representation = e.target.getAttribute('data-type').toUpperCase();
                    inst._recalc && inst._updateOutput('swatch');
                }
            })
        };

        this._components = components;
    }

    _bindEvents() {
        const {_root, options} = this;

        const eventBindings = [

            // Clear color
            _.on(_root.interaction.clear, 'click', () => {
                if (this._draftActive) {
                    this._draftClear();
                } else {
                    this._clearColor();
                }
            }),

            // Select last color on click
            _.on([
                _root.interaction.cancel,
                _root.preview.lastColor
            ], 'click', () => {
                if (this._draftActive) {
                    this._draftCancel();
                } else {
                    this.setHSVA(...(this._lastColor || this._color).toHSVA(), true);
                    this._emit('cancel');
                }
            }),

            // Save color
            _.on(_root.interaction.save, 'click', () => {
                if (this._draftActive) {
                    this._draftSave();
                } else {
                    !this.applyColor() && !options.showAlways && this.hide();
                }
            }),

            // User input
            _.on(_root.interaction.result, ['keyup', 'input'], e => {

                if (this._draftActive) {

                    // In a draft-session a valid entry updates the draft, while an
                    // invalid one is kept in the input field without touching the
                    // sliders, the preview or any committed value.
                    if (this._setDraftFromInput(e.target.value) && !this._initializingActive) {
                        this._emit('change', this._color, 'input', this);
                        this._emit('changestop', 'input', this);
                    }
                } else if (this.setColor(e.target.value, true) && !this._initializingActive) {

                    // Fire listener if initialization is finished and changed color was valid
                    this._emit('change', this._color, 'input', this);
                    this._emit('changestop', 'input', this);
                }

                e.stopImmediatePropagation();
            }),

            // Detect user input and disable auto-recalculation
            _.on(_root.interaction.result, ['focus', 'blur'], e => {
                this._recalc = e.type === 'blur';

                // Keep an invalid entry editable instead of overwriting it
                if (this._recalc && !this._invalidInput) {
                    this._updateOutput(null);
                }
            }),

            // Cancel input detection on color change
            _.on([
                _root.palette.palette,
                _root.palette.picker,
                _root.hue.slider,
                _root.hue.picker,
                _root.opacity.slider,
                _root.opacity.picker
            ], ['mousedown', 'touchstart'], () => {
                // Using the inputs will change the value of it
                this._root.interaction.result.blur();
                this._recalc = true;

                // Any slider interaction works with the last valid color again,
                // so a temporarily invalid text entry is dropped and the field
                // is refreshed with the working color
                this._invalidInput = null;
                this._renderResultInput();
            }, {passive: true})
        ];

        // Provide hiding / showing abilities only if showAlways is false
        if (!options.showAlways) {
            const ck = options.closeWithKey;

            eventBindings.push(

                // Save and hide / show picker
                _.on(_root.button, 'click', () => this.isOpen() ? this.hide() : this.show()),

                // Close with escape key
                _.on(document, 'keyup', e => this.isOpen() && (e.key === ck || e.code === ck) && this.hide()),

                // Cancel selecting if the user taps behind the color picker
                _.on(document, ['touchstart', 'mousedown'], e => {
                    if (this.isOpen() && !_.eventPath(e).some(el => el === _root.app || el === _root.button)) {
                        this.hide();
                    }
                }, {capture: true})
            );
        }

        // Make input adjustable if enabled
        if (options.adjustableNumbers) {
            const ranges = {
                rgba: [255, 255, 255, 1],
                hsva: [360, 100, 100, 1],
                hsla: [360, 100, 100, 1],
                cmyk: [100, 100, 100, 100]
            };

            _.adjustableInputNumbers(_root.interaction.result, (o, step, index) => {
                const range = ranges[this.getColorRepresentation().toLowerCase()];

                if (range) {
                    const max = range[index];

                    // Calculate next reasonable number
                    const nv = o + (max >= 100 ? step * 1000 : step);

                    // Apply range of zero up to max, fix floating-point issues
                    return nv <= 0 ? 0 : Number((nv < max ? nv : max).toPrecision(3));
                }

                return o;
            });
        }

        if ((options.autoReposition || options.closeOnScroll) && !options.inline) {
            let timeout = null;
            const that = this;

            // Re-calc position on window resize, scroll and wheel
            eventBindings.push(
                _.on(window, ['scroll', 'resize'], () => {
                    if (that.isOpen()) {

                        if (options.closeOnScroll) {
                            that.hide();
                        }

                        if (timeout === null) {
                            timeout = setTimeout(() => timeout = null, 100);

                            // Update position on every frame
                            requestAnimationFrame(function rs() {
                                that._rePositioningPicker();
                                (timeout !== null) && requestAnimationFrame(rs);
                            });
                        } else {
                            clearTimeout(timeout);
                            timeout = setTimeout(() => timeout = null, 100);
                        }
                    }
                }, {capture: true})
            );
        }

        // Save bindings
        this._eventBindings = eventBindings;
    }

    _rePositioningPicker() {
        const {options} = this;

        // No repositioning needed if inline
        if (!options.inline) {
            const success = this._nanopop.update({
                container: document.body.getBoundingClientRect(),
                position: options.position
            });

            if (!success) {
                const el = this._root.app;
                const eb = el.getBoundingClientRect();
                el.style.top = `${(window.innerHeight - eb.height) / 2}px`;
                el.style.left = `${(window.innerWidth - eb.width) / 2}px`;
            }
        }
    }

    /**
     * Writes the working color in the currently active representation
     * into the text field. A temporarily invalid entry is left untouched.
     */
    _renderResultInput() {
        const {_root, _color, options} = this;

        if (this._invalidInput || !_root.interaction.type()) {
            return;
        }

        // Construct function name and call if present
        const method = `to${_root.interaction.type().getAttribute('data-type')}`;
        _root.interaction.result.value = typeof _color[method] === 'function' ?
            _color[method]().toString(options.outputPrecision) : '';
    }

    _updateOutput(eventSource) {
        this._renderResultInput();

        if (this._draftActive) {

            // Only slider edits move the live draft-preview. Representation
            // switches and programmatic control-syncs merely refresh the text
            // so they can neither reset a pending clear nor fire change-events.
            if (eventSource === 'slider') {
                this._draftCleared = false;
                this._refreshDraftPreview();

                if (!this._initializingActive && this._recalc) {
                    this._emit('change', this._color, 'slider', this);
                }
            }

            return;
        }

        // Fire listener if initialization is finished
        if (!this._initializingActive && this._recalc) {
            this._emit('change', this._color, eventSource, this);
        }
    }

    _clearColor(silent = false) {
        const {_root, options} = this;

        // Change only the button color if it isn't customized
        if (!options.useAsButton) {
            _root.button.style.setProperty('--pcr-color', 'rgba(0, 0, 0, 0.15)');
        }

        _root.button.classList.add('clear');

        if (!options.showAlways) {
            this.hide();
        }

        // Outside of a draft-session clearing is a committed state:
        // there is no baseline a Cancel could restore to anymore
        if (!this._draftActive) {
            this._lastColor = null;
        }

        if (!this._initializingActive && !silent) {

            // Fire listener
            this._emit('save', null);
            this._emit('clear');
        }
    }

    _parseLocalColor(str) {
        const {values, type, a} = parseToHSVA(str);
        const {lockOpacity} = this.options;
        const alphaMakesAChange = a !== undefined && a !== 1;

        // If no opacity is applied, add undefined at the very end which gets
        // Set to 1 in setHSVA
        if (values && values.length === 3) {
            values[3] = undefined;
        }

        return {
            values: (!values || (lockOpacity && alphaMakesAChange)) ? null : values,
            type
        };
    }

    _t(key) {
        return this.options.i18n[key] || Pickr.I18N_DEFAULTS[key];
    }

    _emit(event, ...args) {
        this._eventListener[event].forEach(cb => cb(...args, this));
    }

    on(event, cb) {
        this._eventListener[event].push(cb);
        return this;
    }

    off(event, cb) {
        const callBacks = (this._eventListener[event] || []);
        const index = callBacks.indexOf(cb);

        if (~index) {
            callBacks.splice(index, 1);
        }

        return this;
    }

    /**
     * Appends a color to the swatch palette
     * @param color
     * @returns {boolean}
     */
    addSwatch(color) {
        const {values} = this._parseLocalColor(color);

        if (values) {
            const {_swatchColors, _root} = this;
            const color = HSVaColor(...values);

            // Create new swatch HTMLElement
            const el = _.createElementFromString(
                `<button type="button" style="--pcr-color: ${color.toRGBA().toString(0)}" aria-label="${this._t('btn:swatch')}"/>`
            );

            // Append element and save swatch data
            _root.swatches.appendChild(el);
            _swatchColors.push({el, color});

            // Bind event
            this._eventBindings.push(
                _.on(el, 'click', () => {
                    this.setHSVA(...color.toHSVA(), true);
                    this._emit('swatchselect', color);
                    this._emit('change', color, 'swatch', this);
                })
            );

            return true;
        }

        return false;
    }

    /**
     * Removes a swatch color by it's index
     * @param index
     * @returns {boolean}
     */
    removeSwatch(index) {
        const swatchColor = this._swatchColors[index];

        // Check swatch data
        if (swatchColor) {
            const {el} = swatchColor;

            // Remove HTML child and swatch data
            this._root.swatches.removeChild(el);
            this._swatchColors.splice(index, 1);
            return true;
        }

        return false;
    }

    /**
     * Applies the working color to the committed button and comparison preview
     */
    _commitColorVisuals() {
        const {preview, button} = this._root;
        const cssRGBaString = this._color.toRGBA().toString(0);

        preview.lastColor.style.setProperty('--pcr-color', cssRGBaString);

        if (!this.options.useAsButton) {
            button.style.setProperty('--pcr-color', cssRGBaString);
        }

        button.classList.remove('clear');
    }

    applyColor(silent = false) {

        // During a draft-session applying the current state commits the draft,
        // a pending clear is committed as null instead of a color
        if (this._draftActive) {
            return this._draftSave(silent);
        }

        // Change preview and current color
        this._commitColorVisuals();

        // Save last color
        this._lastColor = this._color.clone();

        // Fire listener
        if (!this._initializingActive && !silent) {
            this._emit('save', this._color);
        }

        return this;
    }

    /**
     * Destroys all functionalities
     */
    destroy() {

        // Cancel setup-frame if set
        cancelAnimationFrame(this._setupAnimationFrame);

        // Unbind events
        this._eventBindings.forEach(args => _.off(...args));

        // Destroy sub-components
        if (this._components) {
            Object.keys(this._components)
                .forEach(key => this._components[key].destroy());
        }
    }

    /**
     * Destroys all functionalities and removes
     * the pickr element.
     */
    destroyAndRemove() {
        this.destroy();
        const {root, app} = this._root;

        // Remove element
        if (root.parentElement) {
            root.parentElement.removeChild(root);
        }

        // Remove .pcr-app
        app.parentElement.removeChild(app);

        // There are references to various DOM elements stored in the pickr instance
        // This cleans all of them to avoid detached DOMs
        Object.keys(this)
            .forEach(key => this[key] = null);
    }

    /**
     * Hides the color-picker ui.
     */
    hide() {
        if (this.isOpen()) {

            // Closing an open draft-session discards an uncommitted draft and
            // restores the committed baseline (which may have been replaced by
            // an external setColor call during the session).
            if (this._draftActive) {
                this._draftCancel(true);
            }

            this._root.app.classList.remove('visible');
            this._emit('hide');
            return true;
        }

        return false;
    }

    /**
     * Shows the color-picker ui.
     */
    show() {
        if (!this.options.disabled && !this.isOpen()) {
            this._root.app.classList.add('visible');
            this._rePositioningPicker();

            if (this.options.draft) {
                this._beginDraftSession();
            }

            this._emit('show', this._color);
            return this;
        }

        return false;
    }

    /**
     * @return {boolean} If the color picker is currently open
     */
    isOpen() {
        return this._root.app.classList.contains('visible');
    }

    /**
     * Set a specific color.
     * @param h Hue
     * @param s Saturation
     * @param v Value
     * @param a Alpha channel (0 - 1)
     * @param silent If the button should not change the color
     * @return boolean if the color has been accepted
     */
    setHSVA(h = 360, s = 0, v = 0, a = 1, silent = false) {

        // Deactivate color calculation
        const recalc = this._recalc; // Save state
        this._recalc = false;

        // Validate input
        if (h < 0 || h > 360 || s < 0 || s > 100 || v < 0 || v > 100 || a < 0 || a > 1) {
            return false;
        }

        // Override current color and re-active color calculation
        this._color = HSVaColor(h, s, v, a);

        if (this._draftActive) {

            // The working color changed without a slider gesture: a pending
            // clear is resolved and any invalid text is superseded. Resetting
            // the flags before syncing the controls makes the palette callback
            // refresh the preview with the new working color.
            this._draftCleared = false;
            this._invalidInput = null;

            // Sliders, text and swatches edit the same draft only, the
            // committed baseline and the button color stay untouched. The text
            // field is always refreshed so it stays in sync even while focused
            this._syncControlsToColor();
            this._renderResultInput();

            this._recalc = recalc;
            return true;
        }

        // Update slider and palette
        if (this._components) {
            const {hue, opacity, palette} = this._components;
            hue.update((h / 360));
            opacity.update(a);
            palette.update(s / 100, 1 - (v / 100));
        }

        // Check if call is silent
        if (!silent) {
            this.applyColor();
        }

        // Update output if recalculation is enabled
        if (recalc) {
            this._updateOutput();
        }

        // Restore old state
        this._recalc = recalc;
        return true;
    }

    /**
     * Tries to parse a string which represents a color.
     * Examples: #fff
     *           rgb 10 10 200
     *           hsva 10 20 5 0.5
     * @param string
     * @param silent
     */
    setColor(string, silent = false) {

        // Remember colors set before initialization finished, otherwise
        // the setup frame would override them with the default color
        if (this._initializingActive) {
            this.options.default = string;
        }

        // While a draft-session is open an external setColor call replaces the
        // committed baseline without touching the uncommitted draft
        if (this._draftActive) {
            return this._setExternalBaseline(string);
        }

        // Check if null
        if (string === null) {
            this._clearColor(silent);
            return true;
        }

        const {values, type} = this._parseLocalColor(string);

        // Check if color is ok
        if (values) {

            // Change selected color format
            const utype = type.toUpperCase();
            const {options} = this._root.interaction;
            const target = options.find(el => el.getAttribute('data-type') === utype);

            // Auto select only if not hidden
            if (target && !target.hidden) {
                for (const el of options) {
                    el.classList[el === target ? 'add' : 'remove']('active');
                }
            }

            // Update color (fires 'save' event if silent is 'false')
            if (!this.setHSVA(...values, silent)) {
                return false;
            }

            // Update representation (fires 'change' event)
            return this.setColorRepresentation(utype);
        }

        return false;
    }

    /**
     * Moves the hue / opacity / palette controls to the working color
     */
    _syncControlsToColor() {
        if (this._components) {
            const {h, s, v, a} = this._color;
            const {hue, opacity, palette} = this._components;
            hue.update(h / 360);
            opacity.update(a);
            palette.update(s / 100, 1 - (v / 100));
        }
    }

    /**
     * Reflects the draft in the current-color preview. A pending clear is
     * shown with the same placeholder as a cleared button.
     */
    _refreshDraftPreview() {
        const {currentColor} = this._root.preview;
        currentColor.style.setProperty(
            '--pcr-color',
            this._draftCleared ? 'rgba(0, 0, 0, 0.15)' : this._color.toRGBA().toString(0)
        );
    }

    /**
     * Opens a draft edit-session, snapshotting the committed value as the
     * baseline Cancel will restore.
     */
    _beginDraftSession() {
        this._draftActive = true;
        this._draftBaseline = this._lastColor ? this._lastColor.clone() : null;
        this._draftCleared = this._lastColor === null;
        this._invalidInput = null;

        // Control-sync triggers slider callbacks, keep recalculation disabled
        // for it so opening the panel neither emits change-events nor resets
        // the cleared-state
        const recalc = this._recalc;
        this._recalc = false;

        // Start from the committed color, sliders and text included
        if (this._draftBaseline) {
            this._color = this._draftBaseline.clone();
            this._syncControlsToColor();
        }

        this._recalc = recalc;

        if (this._draftBaseline) {
            this._renderResultInput();
        } else {

            // A cleared baseline opens with an empty field and a placeholder
            // preview until the user picks a color again
            this._root.interaction.result.value = '';
        }

        this._refreshDraftPreview();
    }

    /**
     * Commits the draft: a pending clear is committed as null, otherwise the
     * working color becomes the new committed value.
     */
    _draftSave(silent = false) {
        const wasCleared = this._draftCleared;

        if (this.options.showAlways) {

            // The panel can not close, keep the session alive and make the
            // committed draft the new baseline
            this._draftBaseline = wasCleared ? null : this._color.clone();
            this._draftCleared = false;
            this._invalidInput = null;

            if (wasCleared) {
                this._lastColor = null;
                this._root.button.classList.add('clear');
            } else {
                this._lastColor = this._color.clone();
                this._commitColorVisuals();
            }

            if (!this._initializingActive && !silent) {
                this._emit('save', wasCleared ? null : this._color);
                wasCleared && this._emit('clear');
            }

            return this;
        }

        this._draftActive = false;
        this._draftBaseline = null;
        this._draftCleared = false;
        this._invalidInput = null;

        if (wasCleared) {

            // _clearColor hides the panel and fires save(null) / clear
            this._clearColor(silent);
        } else {
            this.applyColor(silent);

            if (!silent) {
                this.hide();
            }
        }

        return this;
    }

    /**
     * Discards the draft and restores the committed baseline, which may have
     * been replaced by an external setColor call while the panel was open.
     */
    _draftCancel(keepOpen = false) {
        const baseline = this._draftBaseline;

        // With an always-visible panel there is no open/close cycle, so the
        // session stays alive and simply resets to the committed baseline
        const persistSession = this.options.showAlways;

        if (!persistSession) {
            this._draftActive = false;
            this._draftBaseline = null;
            this._draftCleared = false;
        }

        this._invalidInput = null;

        if (baseline) {
            this._color = baseline.clone();

            if (!persistSession) {
                this._lastColor = baseline.clone();
            } else {
                this._draftCleared = false;
            }

            // Control-sync must neither emit change-events nor reset the state
            const recalc = this._recalc;
            this._recalc = false;
            this._syncControlsToColor();
            this._recalc = recalc;

            this._renderResultInput();
        } else {

            // The baseline is a committed clear
            if (!persistSession) {
                this._lastColor = null;
            } else {
                this._draftCleared = true;
            }

            this._root.interaction.result.value = '';
        }

        if (persistSession) {
            this._refreshDraftPreview();
        }

        if (!this._initializingActive) {
            this._emit('cancel');
        }

        if (!keepOpen && !persistSession) {
            this.hide();
        }

        return this;
    }

    /**
     * Marks the draft as a pending clear. The working color remains available
     * on the sliders, but Save will commit null until a color is edited again.
     */
    _draftClear() {
        this._draftCleared = true;
        this._invalidInput = null;

        // No color is selected, the empty field mirrors the placeholder preview
        this._root.interaction.result.value = '';
        this._refreshDraftPreview();
    }

    /**
     * Applies text typed into the input field to the draft. Invalid text is
     * retained in the field and never reaches sliders, preview or saved value.
     * @returns {boolean} whether the entry could be parsed
     */
    _setDraftFromInput(str) {
        const {values, type} = this._parseLocalColor(str);

        if (!values) {
            this._invalidInput = str;
            return false;
        }

        this._invalidInput = null;

        // Change selected color format, mirroring setColor
        const utype = type.toUpperCase();
        const {options} = this._root.interaction;
        const target = options.find(el => el.getAttribute('data-type') === utype);

        if (target && !target.hidden) {
            for (const el of options) {
                el.classList[el === target ? 'add' : 'remove']('active');
            }
        }

        if (!this.setHSVA(...values, true)) {
            return false;
        }

        // Refresh the text in the chosen representation
        this.setColorRepresentation(utype);

        // A valid entry resolves a pending clear and updates the live preview
        this._draftCleared = false;
        this._refreshDraftPreview();
        return true;
    }

    /**
     * Handles an external setColor call during an open draft-session: the
     * external value becomes the new committed baseline while the uncommitted
     * draft stays on screen.
     */
    _setExternalBaseline(string) {
        const {button, preview} = this._root;

        if (string === null) {
            this._draftBaseline = null;
            this._lastColor = null;

            // The committed value is now a clear, reflect it on the button
            if (!this.options.useAsButton) {
                button.style.setProperty('--pcr-color', 'rgba(0, 0, 0, 0.15)');
            }

            button.classList.add('clear');
            return true;
        }

        const {values} = this._parseLocalColor(string);

        if (!values) {
            return false;
        }

        this._draftBaseline = HSVaColor(...values);
        this._lastColor = this._draftBaseline.clone();

        // The external value is the new committed value: update button and the
        // comparison preview while the draft (working color, sliders and text)
        // remains untouched on screen
        const workingColor = this._color;
        this._color = this._draftBaseline.clone();
        this._commitColorVisuals();
        preview.lastColor.style.setProperty(
            '--pcr-color',
            this._draftBaseline.toRGBA().toString(0)
        );
        this._color = workingColor;

        return true;
    }

    /**
     * Changes the color _representation.
     * Allowed values are HEX, RGB, HSV, HSL and CMYK
     * @param type
     * @returns {boolean} if the selected type was valid.
     */
    setColorRepresentation(type) {

         // Force uppercase to allow a case-sensitive comparison
        type = type.toUpperCase();

        // Find button with given type and trigger click event
        return !!this._root.interaction.options
            .find(v => v.getAttribute('data-type').startsWith(type) && !v.click());
    }

    /**
     * Returns the current color representation. See setColorRepresentation
     * @returns {*}
     */
    getColorRepresentation() {
        return this._representation;
    }

    /**
     * @returns HSVaColor Current HSVaColor object.
     */
    getColor() {
        return this._color;
    }

    /**
     * Returns the currently selected color.
     * @returns {{a, toHSVA, toHEXA, s, v, h, clone, toCMYK, toHSLA, toRGBA}}
     */
    getSelectedColor() {
        return this._lastColor;
    }

    /**
     * @returns The root HTMLElement with all his components.
     */
    getRoot() {
        return this._root;
    }

    /**
     * Disable pickr
     */
    disable() {
        this.hide();
        this.options.disabled = true;
        this._root.button.classList.add('disabled');
        return this;
    }

    /**
     * Enable pickr
     */
    enable() {
        this.options.disabled = false;
        this._root.button.classList.remove('disabled');
        return this;
    }
}
