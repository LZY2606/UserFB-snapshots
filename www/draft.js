import Pickr from '/src/js/pickr.js';

const logEl = document.querySelector('.log');

const log = (...parts) => {
    logEl.textContent = `${parts.map(String).join(' ')}\n${logEl.textContent}`;
};

// A small set of external "themes". Pressing one of these calls setColor()
// from outside the pickr, including while an edit-session is open.
const themes = [
    {name: 'Ocean', color: '#1e88e5'},
    {name: 'Forest', color: 'rgba(46, 125, 50, 0.9)'},
    {name: 'Sunset', color: 'hsla(14, 90%, 55%, 1)'},
    {name: 'Grape', color: '#6a1b9a'},
    {name: 'No color', color: null}
];

const pickr = Pickr.create({
    el: '.draft-picker',
    theme: 'classic',
    default: '#42445a',
    draft: true,

    swatches: [
        'rgba(244, 67, 54, 1)',
        'rgba(33, 150, 243, 0.75)',
        'rgba(0, 150, 136, 0.75)',
        'rgba(255, 193, 7, 1)'
    ],

    components: {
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
            clear: true,
            save: true,
            cancel: true
        }
    }
});

const themeContainer = document.querySelector('.themes');
for (const {name, color} of themes) {
    const button = document.createElement('button');
    button.type = 'button';
    button.textContent = name;

    if (color) {
        button.style.setProperty('--theme-color', color);
        button.classList.add('theme-color');
    } else {
        button.classList.add('theme-clear');
    }

    button.addEventListener('click', () => {
        const accepted = pickr.setColor(color);
        log(`external setColor(${color ?? 'null'}) ->`, accepted);
    });

    themeContainer.appendChild(button);
}

pickr
    .on('init', () => log('init'))
    .on('show', color => log('show', color.toRGBA().toString(0)))
    .on('hide', () => log('hide'))
    .on('save', color => log('save', color ? color.toRGBA().toString(0) : null))
    .on('clear', () => log('clear'))
    .on('cancel', () => log('cancel'))
    .on('change', (color, source) => log('change', source, color.toRGBA().toString(0)))
    .on('changestop', source => log('changestop', source))
    .on('swatchselect', color => log('swatchselect', color.toRGBA().toString(0)));
