import {afterEach, beforeAll, describe, expect, it} from 'vitest';
import Pickr from '../src/js/pickr';

const waitForInit = pickr => new Promise(resolve => pickr.on('init', resolve));

const createPickr = options => {
    const el = document.body.appendChild(document.createElement('div'));
    return Pickr.create({el, theme: 'classic', ...options});
};

// jsdom does not perform layout, give every control a deterministic rect so
// slider / palette drags resolve to known normalized positions
const stubRect = (el, w = 100, h = 100) => {
    el.getBoundingClientRect = () => ({
        x: 0, y: 0, left: 0, top: 0, right: w, bottom: h,
        width: w, height: h, toJSON() {}
    });
};

const FULL_COMPONENTS = {
    preview: true,
    opacity: true,
    hue: true,
    interaction: {
        hex: true,
        rgba: true,
        hsla: true,
        hsva: true,
        cmyk: true,
        input: true,
        save: true,
        cancel: true,
        clear: true
    }
};

const drag = (el, x = 50, y = 50) => {
    el.dispatchEvent(new MouseEvent('mousedown', {clientX: x, clientY: y, bubbles: true, cancelable: true}));
    document.dispatchEvent(new MouseEvent('mouseup', {bubbles: true}));
};

const typeInput = (input, value) => {
    input.value = value;
    input.dispatchEvent(new Event('input', {bubbles: true}));
};

const representationButton = (root, type) =>
    root.interaction.options.find(el => el.getAttribute('data-type') === type);

describe('draft mode', () => {
    const instances = [];

    beforeAll(() => {

        // jsdom does not perform layout, pickr waits for a non-zero width
        Object.defineProperty(HTMLElement.prototype, 'offsetWidth', {
            configurable: true,
            get: () => 1
        });
    });

    afterEach(() => {
        instances.splice(0).forEach(pickr => pickr.destroyAndRemove());
        document.body.innerHTML = '';
    });

    const setup = async (options = {}) => {
        const pickr = createPickr({
            default: '#ff0000',
            draft: true,
            components: FULL_COMPONENTS,
            ...options
        });
        instances.push(pickr);
        await waitForInit(pickr);

        const root = pickr.getRoot();
        for (const group of ['hue', 'opacity', 'palette']) {
            const slider = root[group].slider || root[group].palette;
            const picker = root[group].picker;
            stubRect(slider);
            picker && stubRect(picker, 10, 10);
        }

        // Re-sync so Moveable recomputes its cached position from the stubbed
        // rects instead of keeping the NaN it derived during initialization
        pickr._syncControlsToColor();

        return {pickr, root};
    };

    const trackEvents = pickr => {
        const events = [];
        for (const type of ['show', 'hide', 'save', 'clear', 'cancel', 'change', 'changestop', 'swatchselect']) {
            pickr.on(type, (color, source) => {
                const value = color && typeof color.toHEXA === 'function' ?
                    color.toHEXA().toString() : color;
                events.push({type, value, source});
            });
        }

        return events;
    };

    const saw = (events, type, predicate = () => true) =>
        events.some(event => event.type === type && predicate(event));

    describe('session lifecycle', () => {
        it('opens a session with the committed color as its baseline', async () => {
            const {pickr} = await setup();
            expect(pickr._draftActive).toBe(false);

            pickr.show();
            expect(pickr._draftActive).toBe(true);
            expect(pickr._draftBaseline.toHEXA().toString()).toBe('#FF0000');
            expect(pickr.getColor().toHEXA().toString()).toBe('#FF0000');
        });

        it('edits a draft without touching the committed color', async () => {
            const {pickr, root} = await setup();
            const events = trackEvents(pickr);
            pickr.show();

            drag(root.hue.slider);
            expect(pickr.getColor().toHEXA().toString()).toBe('#00FFFF');
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#FF0000');
            expect(saw(events, 'save')).toBe(false);
            expect(saw(events, 'change', e => e.value === '#00FFFF' && e.source === 'slider')).toBe(true);
        });

        it('commits once on Save and closes', async () => {
            const {pickr, root} = await setup();
            const events = trackEvents(pickr);
            pickr.show();

            drag(root.hue.slider);
            root.interaction.save.dispatchEvent(new MouseEvent('click', {bubbles: true}));

            expect(pickr.isOpen()).toBe(false);
            expect(pickr._draftActive).toBe(false);
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#00FFFF');
            expect(saw(events, 'save', e => e.value === '#00FFFF')).toBe(true);
        });

        it('restores the opening value on Cancel and closes', async () => {
            const {pickr, root} = await setup();
            const events = trackEvents(pickr);
            pickr.show();

            drag(root.hue.slider);
            root.interaction.cancel.dispatchEvent(new MouseEvent('click', {bubbles: true}));

            expect(pickr.isOpen()).toBe(false);
            expect(pickr._draftActive).toBe(false);
            expect(pickr.getColor().toHEXA().toString()).toBe('#FF0000');
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#FF0000');
            expect(saw(events, 'save')).toBe(false);
            expect(saw(events, 'cancel')).toBe(true);
        });

        it('treats closing the panel as a cancel', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            drag(root.hue.slider);

            expect(pickr.hide()).toBe(true);
            expect(pickr._draftActive).toBe(false);
            expect(pickr.getColor().toHEXA().toString()).toBe('#FF0000');
        });

        it('starts a fresh baseline on the next session after saving', async () => {
            const {pickr, root} = await setup();

            pickr.show();
            drag(root.hue.slider);
            root.interaction.save.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#00FFFF');

            pickr.show();
            expect(pickr._draftBaseline.toHEXA().toString()).toBe('#00FFFF');
            root.interaction.cancel.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#00FFFF');
        });

        it('keeps the session alive for showAlways and commits in place', async () => {
            const {pickr, root} = await setup({showAlways: true});
            expect(pickr.isOpen()).toBe(true);

            drag(root.hue.slider);
            const draft = pickr.getColor().toHEXA().toString();
            root.interaction.save.dispatchEvent(new MouseEvent('click', {bubbles: true}));

            expect(pickr.isOpen()).toBe(true);
            expect(pickr._draftActive).toBe(true);
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe(draft);
            expect(pickr._draftBaseline.toHEXA().toString()).toBe(draft);

            drag(root.hue.slider, 10, 10);
            root.interaction.cancel.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.getColor().toHEXA().toString()).toBe(draft);
        });
    });

    describe('shared draft across controls', () => {
        it('sliders, palette, swatches and text edit the same working color', async () => {
            const {pickr, root} = await setup();
            pickr.show();

            drag(root.palette.palette, 100, 0);
            expect([pickr.getColor().s, pickr.getColor().v]).toEqual([100, 100]);

            pickr.addSwatch('#00ff00');
            root.swatches.firstElementChild.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.getColor().toHEXA().toString()).toBe('#00FF00');

            typeInput(root.interaction.result, '#0000ff');
            expect(pickr.getColor().toHEXA().toString()).toBe('#0000FF');

            // Nothing has been committed
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#FF0000');
        });

        it('swatch selection does not commit and reports swatchselect', async () => {
            const {pickr, root} = await setup();
            const events = trackEvents(pickr);
            pickr.show();

            pickr.addSwatch('#00ff00');
            root.swatches.firstElementChild.dispatchEvent(new MouseEvent('click', {bubbles: true}));

            expect(saw(events, 'save')).toBe(false);
            expect(saw(events, 'swatchselect', e => e.value === '#00FF00')).toBe(true);
            expect(saw(events, 'change', e => e.value === '#00FF00' && e.source === 'swatch')).toBe(true);
        });

        it('keeps the text field in sync when a swatch is picked while focused', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            const input = root.interaction.result;

            input.focus();
            input.dispatchEvent(new Event('focus', {bubbles: true}));
            pickr.addSwatch('#00ff00');
            root.swatches.firstElementChild.dispatchEvent(new MouseEvent('click', {bubbles: true}));

            expect(pickr.getColor().toHEXA().toString()).toBe('#00FF00');
            expect(input.value).toContain('00FF00');
        });

        it('replaces an invalid entry via a swatch click', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            const input = root.interaction.result;

            typeInput(input, 'rgba(1, 2');
            expect(pickr._invalidInput).toBe('rgba(1, 2');

            pickr.addSwatch('#00ff00');
            root.swatches.firstElementChild.dispatchEvent(new MouseEvent('click', {bubbles: true}));

            expect(pickr._invalidInput).toBe(null);
            expect(input.value).toContain('00FF00');
        });
    });

    describe('representation switching', () => {
        it('only changes the displayed text, never the underlying color', async () => {
            const {pickr, root} = await setup({default: 'rgba(12, 138, 201, 0.5)'});
            pickr.show();
            const input = root.interaction.result;
            const before = pickr.getColor().toHSVA().toString(4);
            const events = trackEvents(pickr);

            representationButton(root, 'HSLA').click();
            expect(input.value).toBe('hsla(200, 89%, 42%, 0.5)');

            representationButton(root, 'CMYK').click();
            representationButton(root, 'HEXA').click();
            expect(input.value).toBe('#0C8AC980');

            representationButton(root, 'RGBA').click();
            expect(input.value).toBe('rgba(12, 138, 201, 0.5)');
            expect(pickr.getColor().toHSVA().toString(4)).toBe(before);
            expect(saw(events, 'change')).toBe(false);
        });

        it('does not lose alpha precision through a rounded hex display', async () => {
            const {pickr, root} = await setup({default: 'rgba(0, 0, 0, 0.1)'});
            pickr.show();
            const input = root.interaction.result;

            representationButton(root, 'HEXA').click();
            expect(input.value).toBe('#0000001A');

            representationButton(root, 'RGBA').click();
            expect(pickr.getColor().a).toBeCloseTo(0.1, 10);
            expect(input.value).toBe('rgba(0, 0, 0, 0.1)');
        });
    });

    describe('invalid text input', () => {
        it('keeps invalid text editable and isolates it from the color', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            const input = root.interaction.result;
            const before = pickr.getColor().toHEXA().toString();

            typeInput(input, 'rgba(12, 138');
            expect(input.value).toBe('rgba(12, 138');
            expect(pickr.getColor().toHEXA().toString()).toBe(before);
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#FF0000');

            // Blur must not overwrite the entry
            input.dispatchEvent(new Event('blur', {bubbles: true}));
            expect(input.value).toBe('rgba(12, 138');
        });

        it('never lets invalid text reach the saved value', async () => {
            const {pickr, root} = await setup();
            const events = trackEvents(pickr);
            pickr.show();
            const input = root.interaction.result;

            // A valid edit establishes a draft, then an invalid entry follows
            typeInput(input, '#00ff00');
            typeInput(input, 'rgba(12, 138');
            expect(pickr._invalidInput).toBe('rgba(12, 138');

            root.interaction.save.dispatchEvent(new MouseEvent('click', {bubbles: true}));

            // The last valid color is committed, never the invalid text
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#00FF00');
            expect(saw(events, 'save', e => e.value === '#00FF00')).toBe(true);
        });

        it('recovers as soon as a valid color is typed', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            const input = root.interaction.result;

            typeInput(input, 'rgba(1, 2');
            expect(pickr._invalidInput).toBe('rgba(1, 2');

            typeInput(input, '#00ff00');
            expect(pickr._invalidInput).toBe(null);
            expect(pickr.getColor().toHEXA().toString()).toBe('#00FF00');
            expect(input.value).toBe('#00FF00');
        });

        it('drops the invalid entry when a slider is used', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            const input = root.interaction.result;

            typeInput(input, 'rgba(1, 2');
            drag(root.hue.slider);
            expect(pickr._invalidInput).toBe(null);
            expect(input.value).not.toBe('rgba(1, 2');
            expect(pickr.getColor().toHEXA().toString()).toBe('#00FFFF');
        });
    });

    describe('external updates while editing', () => {
        it('uses the external color as the new baseline while keeping the draft', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            drag(root.hue.slider);
            const draft = pickr.getColor().toHEXA().toString();

            expect(pickr.setColor('#00ff00')).toBe(true);

            // Draft and text field stay on the user's uncommitted color
            expect(pickr.getColor().toHEXA().toString()).toBe(draft);
            expect(root.interaction.result.value).toBe(draft);

            // The external color is the new committed baseline
            expect(pickr._draftBaseline.toHEXA().toString()).toBe('#00FF00');
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#00FF00');

            // Cancel now restores the externally provided baseline
            root.interaction.cancel.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.getColor().toHEXA().toString()).toBe('#00FF00');
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#00FF00');
        });

        it('still saves the draft after an external baseline update', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            drag(root.hue.slider);
            const draft = pickr.getColor().toHEXA().toString();

            pickr.setColor('#00ff00');
            root.interaction.save.dispatchEvent(new MouseEvent('click', {bubbles: true}));

            expect(pickr.getSelectedColor().toHEXA().toString()).toBe(draft);
        });

        it('handles an external clear as a null baseline', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            drag(root.hue.slider);

            expect(pickr.setColor(null)).toBe(true);
            expect(pickr._draftBaseline).toBe(null);
            expect(pickr.getSelectedColor()).toBe(null);
            expect(pickr.getColor().toHEXA().toString()).toBe('#00FFFF');

            root.interaction.cancel.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.getSelectedColor()).toBe(null);
        });

        it('ignores unparseable external values', async () => {
            const {pickr} = await setup();
            pickr.show();
            const baseline = pickr._draftBaseline.toHEXA().toString();

            expect(pickr.setColor('not-a-color')).toBe(false);
            expect(pickr._draftBaseline.toHEXA().toString()).toBe(baseline);
            expect(pickr.getColor().toHEXA().toString()).toBe('#FF0000');
        });

        it('updates only the committed preview, never the draft preview', async () => {
            const {pickr, root} = await setup();
            pickr.show();
            drag(root.hue.slider);

            const currentBefore = root.preview.currentColor.style.getPropertyValue('--pcr-color');
            pickr.setColor('#00ff00');

            expect(root.preview.lastColor.style.getPropertyValue('--pcr-color')).toContain('0, 255, 0');
            expect(root.preview.currentColor.style.getPropertyValue('--pcr-color')).toBe(currentBefore);
        });

        it('does not emit save for an in-session external update', async () => {
            const {pickr} = await setup();
            const events = trackEvents(pickr);
            pickr.show();

            pickr.setColor('#00ff00');
            pickr.setColor(null);

            expect(saw(events, 'save')).toBe(false);
            expect(saw(events, 'change')).toBe(false);
        });
    });

    describe('clearing and transparency', () => {
        it('marks a pending clear without closing or committing', async () => {
            const {pickr, root} = await setup();
            const events = trackEvents(pickr);
            pickr.show();

            root.interaction.clear.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.isOpen()).toBe(true);
            expect(pickr._draftCleared).toBe(true);
            expect(root.interaction.result.value).toBe('');
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#FF0000');
            expect(saw(events, 'save')).toBe(false);
        });

        it('resolves a pending clear when a color is edited', async () => {
            const {pickr, root} = await setup();
            pickr.show();

            root.interaction.clear.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            drag(root.hue.slider);
            expect(pickr._draftCleared).toBe(false);

            root.interaction.save.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#00FFFF');
        });

        it('commits null when a pending clear is saved', async () => {
            const {pickr, root} = await setup();
            const events = trackEvents(pickr);
            pickr.show();

            root.interaction.clear.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            root.interaction.save.dispatchEvent(new MouseEvent('click', {bubbles: true}));

            expect(pickr.isOpen()).toBe(false);
            expect(pickr.getSelectedColor()).toBe(null);
            expect(saw(events, 'save', e => e.value === null)).toBe(true);
            expect(saw(events, 'clear')).toBe(true);
        });

        it('keeps alpha edits in the draft and restores it on cancel', async () => {
            const {pickr, root} = await setup({default: 'rgba(255, 0, 0, 1)'});
            pickr.show();

            drag(root.opacity.slider, 0, 25);
            expect(pickr.getColor().a).toBe(0.25);
            expect(pickr._draftBaseline.a).toBe(1);

            root.interaction.cancel.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.getColor().a).toBe(1);
        });

        it('supports fully transparent colors', async () => {
            const {pickr, root} = await setup({default: 'rgba(0, 0, 0, 0)'});
            pickr.show();
            expect(pickr._draftBaseline.a).toBe(0);

            drag(root.opacity.slider, 0, 50);
            root.interaction.save.dispatchEvent(new MouseEvent('click', {bubbles: true}));
            expect(pickr.getSelectedColor().a).toBe(0.5);
        });

        it('locks alpha at 1 and rejects alpha-bearing input', async () => {
            const {pickr, root} = await setup({lockOpacity: true});
            pickr.show();

            // The opacity control is disabled, dragging it changes nothing
            drag(root.opacity.slider, 0, 30);
            expect(pickr.getColor().a).toBe(1);

            expect(pickr._setDraftFromInput('rgba(1, 2, 3, 0.5)')).toBe(false);
            expect(pickr._setDraftFromInput('#102030')).toBe(true);
            expect(pickr.getColor().a).toBe(1);
        });
    });
});

describe('legacy (non-draft) behavior', () => {
    const instances = [];

    beforeAll(() => {
        Object.defineProperty(HTMLElement.prototype, 'offsetWidth', {
            configurable: true,
            get: () => 1
        });
    });

    afterEach(() => {
        instances.splice(0).forEach(pickr => pickr.destroyAndRemove());
        document.body.innerHTML = '';
    });

    const setup = async (options = {}) => {
        const pickr = createPickr({default: '#ff0000', components: FULL_COMPONENTS, ...options});
        instances.push(pickr);
        await waitForInit(pickr);
        const root = pickr.getRoot();
        for (const group of ['hue', 'opacity', 'palette']) {
            const slider = root[group].slider || root[group].palette;
            const picker = root[group].picker;
            stubRect(slider);
            picker && stubRect(picker, 10, 10);
        }

        // Re-sync so Moveable recomputes its cached position from the stubbed
        // rects instead of keeping the NaN it derived during initialization
        pickr._syncControlsToColor();

        return {pickr, root};
    };

    it('never activates a draft session', async () => {
        const {pickr} = await setup();
        pickr.show();
        expect(pickr._draftActive).toBe(false);
    });

    it('commits a non-silent setHSVA immediately', async () => {
        const {pickr} = await setup();
        expect(pickr.setHSVA(120, 100, 100, 1)).toBe(true);
        expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#00FF00');
    });

    it('updates the button live with comparison disabled', async () => {
        const {pickr, root} = await setup({comparison: false});
        pickr.show();
        const before = root.button.style.getPropertyValue('--pcr-color');

        drag(root.hue.slider);
        const after = root.button.style.getPropertyValue('--pcr-color');

        expect(after).not.toBe(before);
    });

    it('cancel restores the previous color and clear commits null', async () => {
        const {pickr, root} = await setup();
        pickr.show();

        drag(root.hue.slider);
        root.interaction.save.dispatchEvent(new MouseEvent('click', {bubbles: true}));
        expect(pickr.getSelectedColor().toHEXA().toString()).toBe('#00FFFF');

        drag(root.hue.slider, 25, 25);
        root.interaction.cancel.dispatchEvent(new MouseEvent('click', {bubbles: true}));
        expect(pickr.getColor().toHEXA().toString()).toBe('#00FFFF');

        root.interaction.clear.dispatchEvent(new MouseEvent('click', {bubbles: true}));
        expect(pickr.getSelectedColor()).toBe(null);
    });
});
