const HEADER = `
#  ▄███████████████                   ▄▄▄████████▒░      ▄▄▄
# ████████████████████▒░      ██████████████████▒░   ▄█████████▄
# ░▒▒▒▒▒█████▒▒▒▒▒███▒░        ▒███████████▒▒▒▒▒░  ▄█████████████▄
#      █████████░░▒▒▒░███░   ███▒░▒▒▒▒█████▒░░░░  ██████▀   ▀██████░
#     ████████▒▒░ ░░░ ███▒░  ███▒ ░░░░█████▒░    ██████       ██████▒
#    ▄███▒▒▒▒▒░░     ███▒░  ███▒░     ░██████▄   ▄██████▒░
#    ███▒░░░░░      ▐████▄▄███▒░      ░█████▒░    ░▒█████████████▒▒░
#    ██▒░            ▐███████▒░        ░▒██▒░      ░░▒█████████▒▒░
#    ░▒░              ▒▒▒▒▒▒▒░          ░▒▒░         ░░▒▒▒▒▒▒▒░░░
#     ░               ░░░░░░░            ░░            ░░░░░░░
#          ▄██████▄░ ▄██████▄░ ▄██████▄░ ▄██████▄░ ▄██████▄░
#          ████████▒░████████▒░████████▒░████████▒░████████▒░
#          ▀██████▀░ ▀██████▀░ ▀██████▀░ ▀██████▀░ ▀██████▀░
#           ░▒▒▒▒▒░   ░▒▒▒▒▒░   ░▒▒▒▒▒░   ░▒▒▒▒▒░   ░▒▒▒▒▒░
#          ▄██████▄░ ▄██████▄░ ▄██████▄░ ▄██████▄░ ▄██████▄░
#          ████████▒░████████▒░████████▒░████████▒░████████▒░
#          ▀██████▀░ ▀██████▀░ ▀██████▀░ ▀██████▀░ ▀██████▀░
#           ░▒▒▒▒▒░   ░▒▒▒▒▒░   ░▒▒▒▒▒░   ░▒▒▒▒▒░   ░▒▒▒▒▒░
#            ░░░░░  ▄█████████████████████████████▄░ ░░░░░
#                   ███████████████████████████████▒░
#                   ▀█████████████████████████████▀░
#                    ▀▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒▒
#                     ░░░░░░░░░░░░░░░░░░░░░░░░░░░░░
#
#                  FUTO Keyboard Theme Configuration
#                        Format version: 1.0
#
# Although there are comments to help you, please check our guide for
# more information. It can be found at:
#                      https://docs.keyboard.futo.tech/theme/advanced
#
# If blindly editing configuration files isn't your thing, there is a
# much easier way which is our theme editor web app. You can see live
# realtime previews of the keyboard with different sizes or languages
# as well as an easy editing interface. Try it out at:
#                             https://keyboard.futo.tech/theme-editor
#
# Have fun theming!
# -------------------------------------------------------------------
`.trim();

const toSnake = str => str.replace(/[A-Z]/g, letter => `_${letter.toLowerCase()}`);

export function makeToml(theme, store) {
	let output = "";
	const add = (l) => {
		output = output.trimEnd() + "\n" + l;
	}

	const s = (v) => JSON.stringify(v);
	const asset = (v) => s(store[v].meta.name);

	const rn = (v) => Math.round(v*1000)/1000;
	const rect = (v) => `[${rn(v.left)}, ${rn(v.top)}, ${rn(v.right)}, ${rn(v.bottom)}]`;

	add(HEADER);
	add("\n" + `
name = ${s(theme.name)}
author = ${s(theme.author)}
id = ${s(theme.id)}
version = ${theme.version}
description = ${/*s(theme.description)*/'""'}
`.trim());

	add("\n[options]");
	Object.keys(theme.options).forEach((k) => {
		if(theme.options[k] !== undefined) {
			add(`${toSnake(k)} = ${s(theme.options[k])}`);
		}
	})

	add("\n" + `
# -------------------------------------------------------------------
# There are many colors here, so it'll likely be difficult for you to
# edit them by hand. We would recommend you to use a Material 3 color
# generator or our theme editor linked above. Color format: #RRGGBBAA
# If you change a color, remove its "# inherited" comment if present.
# -------------------------------------------------------------------

[colors]
	`.trim());

	const gapAt = {
		secondary: true,
		tertiary: true,
		background: true,
		surface: true,
		surfaceBright: true,
		error: true,
		outline: true,
		keyboardSurface: true
	};
	Object.keys(theme.colors).forEach((k) => {
		add(`${gapAt[k] ? "\n" : ""}${toSnake(k)} = ${s(theme.colors[k])} ${theme.internal.inheritedColors[k] ? "# inherited" : ""}`);
	});

	if(theme.assets.font) {
		add("\n[options.font]");
		add(`font = ${asset(theme.assets.font)}`)
	}
	if(theme.assets.background.image) {
		add("\n[options.background]");
		add(`image = ${asset(theme.assets.background.image)}`);
		add(`opacity = ${s(theme.assets.background.opacity)}`);
		add(`action_bar_opacity = ${s(theme.assets.background.actionBarOpacity)}`);
		add(`cropping = ${rect(store[theme.assets.background.image].data.cropping)}`);
	}

	if(theme.assets.key.length + theme.assets.icon.length > 0) {
		add("\n" + `
# -------------------------------------------------------------------
# Matchrules will apply a key border or icon to a group of keys based
# on the selector.  They are order-dependent, only the first matching
# rule will be applied.
# -------------------------------------------------------------------
`.trim());
	}
	theme.assets.key.forEach((v) => {
		add("\n[[matchrules.border]]");
		add(`selector = ${s(v.selector)}`);
		add(`asset = ${asset(v.asset)}`);
	});

	theme.assets.icon.forEach((v) => {
		add("\n[[matchrules.icon]]");
		add(`selector = ${s(v.selector)}`);
		add(`asset = ${asset(v.asset)}`);
	});

	if(Object.keys(store).filter((k) => store[k].meta.kind !== "other").length > 0) {
		add("\n" + `
# -------------------------------------------------------------------
# All image assets used above should have a corresponding config here
# -------------------------------------------------------------------
`.trim());
	}
	Object.keys(store).forEach((k) => {
		const asset = store[k];
		if(asset.meta.kind === "background") {
			add(`\n[[asset.border]]`);
			add(`name = ${s(asset.meta.name)}`);
			add(`background_tint = ${s(asset.data.colorKind === "constant" ? asset.data.backgroundConstant : toSnake(asset.data.backgroundToken))}`);
			add(`foreground_tint = ${s(asset.data.colorKind === "constant" ? asset.data.foregroundConstant : toSnake(asset.data.foregroundToken))}`);
			add(`padding = ${rect(asset.data.padding)}`);
			add(`slicing = ${rect(asset.data.slicing)}`);
			add(`gap = ${rect(asset.data.gap)}`);
			add(`target_density = ${s(asset.data.targetDensity)}`);
		}else if(asset.meta.kind === "icon") {
			add(`\n[[asset.icon]]`);
			add(`name = ${s(asset.meta.name)}`);
			add(`target_density = ${s(asset.data.targetDensity)}`);
		}
	});

	return output;
}
