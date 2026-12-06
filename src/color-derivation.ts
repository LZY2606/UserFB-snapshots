// Pure color derivation pipeline, shared by the web editor and the token
// project migration.  This must stay DOM-free so it can run under Node.
//
// Loosely based on androidx.compose.material3.tokens.ColorLightTokens and
// ColorDarkTokens.  Colors need to be specified in an order where a base
// color comes before its first use.

import { HEXtoRGB } from "../core/keyboard/color";
import { fromHCT, toHCT, RGBtoHEX } from "./color";

type ReHCTParams = {
	base?: string;
	baseref?: string;
	ref?: string;
	light?: Record<string, number>;
	dark?: Record<string, number>;
	both?: Record<string, number>;
};

const reHCT = (params: ReHCTParams) => {
	return (colors: Record<string, string>): string => {
		const base = params.baseref ?? params.base;
		const light = params.light ?? params.both;
		const dark = params.dark ?? light;
		const ref = params.baseref ?? (params.ref ?? "background");

		const refHct = toHCT(colors[ref] ?? ref);
		const hct = toHCT(colors[base!] ?? base!);

		let activeOverrides = (refHct.t < 50) ? dark : light;
		activeOverrides = {...activeOverrides};

		let alphaComposite = 1.0;
		for(const k of Object.keys(activeOverrides)) {
			if(k.startsWith("a") && k.length == 2) {
				const tk = k.slice(1);
				(activeOverrides as any)[tk] = (hct as any)[tk] + (activeOverrides as any)[k];
			}
		}
		let newColor = fromHCT({...hct, ...activeOverrides} as any);

		if(alphaComposite < 1.0) {
			const oldRGB = HEXtoRGB(colors[base!] ?? base!);
			const intermediateRGB = HEXtoRGB(newColor);

			const newRGB = {
				r: intermediateRGB.r * alphaComposite + oldRGB.r * (1 - alphaComposite),
				g: intermediateRGB.g * alphaComposite + oldRGB.g * (1 - alphaComposite),
				b: intermediateRGB.b * alphaComposite + oldRGB.b * (1 - alphaComposite),
				a: 1.0
			};

			newColor = RGBtoHEX(newRGB);
		}

		return newColor;
	};
};

export const InheritableColors: { [name: string]: (colors: Record<string, string>) => string } = {
	background:                 reHCT({baseref: "keyboardSurface", light: {t: 98}, dark: {t: 6}}),
	surface:                    reHCT({base: "background"}),
	surfaceVariant:             reHCT({base: "background", light: {t: 90, ac: 4, ah: 8}, dark: {t: 30, ac: 4, ah: 8}}),
	inverseSurface:             reHCT({base: "background", light: {t: 20}, dark: {t: 90}}),
	surfaceTint:                reHCT({base: "primary"}),

	onBackground:               reHCT({baseref: "background", light: {t: 10}, dark: {t: 90}}),
	onSurface:                  reHCT({baseref: "surface", light: {t: 10}, dark: {t: 90}}),
	onSurfaceVariant:           reHCT({baseref: "surfaceVariant", light: {t: 30}, dark: {t: 80}}),
	inverseOnSurface:           reHCT({baseref: "background", light: {t: 95}, dark: {t: 20}}),

	inversePrimary:             reHCT({base: "primary", light: {t: 80}, dark: {t: 40}}),

	secondary:                  reHCT({base: "primary", light: {ah: -30, t: 40}, dark: {ah: -30, t: 80}}),
	tertiary:                   reHCT({base: "primary", light: {ah: -90, t: 40}, dark: {ah: -90, t: 80}}),

	onPrimary:                  reHCT({baseref: "primary", light: {t: 10}, dark: {t: 90}}),
	onSecondary:                reHCT({baseref: "secondary", light: {t: 20}, dark: {t: 100}}),
	onTertiary:                 reHCT({baseref: "tertiary", light: {t: 20}, dark: {t: 100}}),

	primaryContainer:           reHCT({base: "primary", light: {t: 90}, dark: {t: 30}}),
	secondaryContainer:         reHCT({base: "secondary", light: {t: 90}, dark: {t: 30}}),
	tertiaryContainer:          reHCT({base: "tertiary", light: {t: 90}, dark: {t: 30}}),

	onPrimaryContainer:         reHCT({baseref: "primaryContainer", light: {t: 10}, dark: {t: 90}}),
	onSecondaryContainer:       reHCT({baseref: "secondaryContainer", light: {t: 10}, dark: {t: 90}}),
	onTertiaryContainer:        reHCT({baseref: "tertiaryContainer", light: {t: 10}, dark: {t: 90}}),

	error:                      reHCT({base: "#FF0000", light: {t: 40}, dark: {t: 80}}),
	errorContainer:             reHCT({baseref: "error", light: {t: 30}, dark: {t: 90}}),

	onError:                    reHCT({baseref: "error", light: {t: 20}, dark: {t: 100}}),
	onErrorContainer:           reHCT({baseref: "errorContainer", light: {t: 10}, dark: {t: 90}}),

	outline:                    reHCT({base: "surface", light: {t: 50, a: 0.8}, dark: {t: 60, a: 0.8}}),
	outlineVariant:             reHCT({base: "surface", light: {t: 80, a: 0.4}, dark: {t: 30, a: 0.4}}),

	scrim:                      reHCT({base: "surface", both: {t: 0}}),

	surfaceBright:              reHCT({base: "surface", light: {t: 98}, dark: {t: 24}}),
	surfaceDim:                 reHCT({base: "surface", light: {t: 87}, dark: {t: 6}}),
	surfaceContainer:           reHCT({baseref: "surface", light: {at: -4}, dark: {at: 6}}),
	surfaceContainerHigh:       reHCT({baseref: "surfaceContainer", light: {at: -2}, dark: {at: 5}}),
	surfaceContainerHighest:    reHCT({baseref: "surfaceContainer", light: {at: -4}, dark: {at: 10}}),
	surfaceContainerLow:        reHCT({baseref: "surfaceContainer", light: {at: 2},  dark: {at: -2}}),
	surfaceContainerLowest:     reHCT({baseref: "surfaceContainer", light: {at: 6},  dark: {at: -8}}),

	keyboardSurfaceDim:         reHCT({baseref: "surfaceContainer", light: {at: -4}, dark: {at: -8}}),
	keyboardContainerVariant:   reHCT({baseref: "keyboardContainer", light: {at: -8}, dark: {at: -5}}),
	onKeyboardContainer:        reHCT({baseref: "keyboardContainer", light: {aa: 0.5, t: 10}, dark: {aa: 0.5, t: 90}}),
	keyboardPress:              reHCT({base: "inversePrimary"}),
	keyboardContainerPressed:   reHCT({base: "outline", both: {a: 0.33}}),
	onKeyboardContainerPressed: reHCT({base: "outline", both: {a: 0}}),
};

// Run the existing derivation pipeline over a flat color table.  Every role
// named in `inherited` is derived in declaration order; other roles keep
// their current literal value.  Returns a new table, never mutates the input.
export function deriveColors(
	colors: Record<string, string>,
	inherited: Set<string> | { [name: string]: boolean }
): Record<string, string> {
	const result = {...colors};
	const isInherited = (name: string) => inherited instanceof Set ? inherited.has(name) : inherited[name] === true;

	for(const [k, derive] of Object.entries(InheritableColors)) {
		if(isInherited(k)) {
			result[k] = derive(result);
		}
	}
	return result;
}
