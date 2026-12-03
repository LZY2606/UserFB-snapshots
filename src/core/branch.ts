import type { BranchEdge, BranchingOptions, BranchStep, WizardField } from "./types";

export interface BranchFieldEntry {
    id: string;
    stepId: string;
    el: WizardField;
    defaultValue: string;
}

export interface BranchGraph {
    start: string;
    steps: Map<string, BranchStep>;
}

const TEXT_INPUT_TYPES = new Set(["text", "email", "password", "search", "tel", "url", "number"]);

function isSupportedControl(control: Element): control is WizardField {
    if (control instanceof HTMLInputElement) {
        const type = (control.getAttribute("type") || control.type || "text").toLowerCase();
        return TEXT_INPUT_TYPES.has(type);
    }

    if (control instanceof HTMLTextAreaElement) {
        return true;
    }

    if (control instanceof HTMLSelectElement) {
        return !control.hasAttribute("multiple");
    }

    return false;
}

function normalizeEdge(stepId: string, edge: BranchEdge, index: number): BranchEdge {
    if (!edge || typeof edge !== "object") {
        throw new Error(`branching step "${stepId}" has an invalid edge at position ${index}.`);
    }

    if (edge.to !== null && (typeof edge.to !== "string" || edge.to === "")) {
        throw new Error(`branching step "${stepId}" has an edge with an invalid "to" target.`);
    }

    if (edge.when === undefined || edge.when === null) {
        return { to: edge.to };
    }

    const { field, equals } = edge.when;
    if (typeof field !== "string" || field === "" || typeof equals !== "string") {
        throw new Error(`branching step "${stepId}" has an edge with an invalid "when" condition.`);
    }

    return { to: edge.to, when: { field, equals } };
}

export function buildBranchGraph(config: BranchingOptions, domStepIds: string[]): BranchGraph {
    if (!config || typeof config !== "object") {
        throw new Error("branching configuration must be an object with start and steps.");
    }

    const { start, steps } = config;
    if (typeof start !== "string" || start === "") {
        throw new Error("branching.start must be the id of a content step.");
    }

    if (!Array.isArray(steps) || steps.length === 0) {
        throw new Error("branching.steps must be a non-empty array.");
    }

    const graphSteps = new Map<string, BranchStep>();
    steps.forEach((step) => {
        if (!step || typeof step !== "object" || typeof step.id !== "string" || step.id === "") {
            throw new Error("every branching step needs a non-empty string id.");
        }

        if (graphSteps.has(step.id)) {
            throw new Error(`duplicate branching step id "${step.id}".`);
        }

        if (!Array.isArray(step.dependsOn) || step.dependsOn.some((dep) => typeof dep !== "string" || dep === "")) {
            throw new Error(`branching step "${step.id}" needs a dependsOn array of field ids.`);
        }

        if (!Array.isArray(step.next) || step.next.length === 0) {
            throw new Error(`branching step "${step.id}" needs at least one next edge.`);
        }

        const next = step.next.map((edge, index) => normalizeEdge(step.id, edge, index));
        const defaultCount = next.filter((edge) => !edge.when).length;
        if (defaultCount === 0) {
            throw new Error(`branching step "${step.id}" needs a default edge (an edge without when).`);
        }

        if (defaultCount > 1 || next[next.length - 1].when) {
            throw new Error(`branching step "${step.id}" must have exactly one default edge, placed last.`);
        }

        graphSteps.set(step.id, {
            id: step.id,
            dependsOn: [...step.dependsOn],
            next
        });
    });

    if (!graphSteps.has(start)) {
        throw new Error(`branching.start "${start}" is not one of the configured steps.`);
    }

    const domIds = new Set(domStepIds);
    graphSteps.forEach((_, id) => {
        if (!domIds.has(id)) {
            throw new Error(`branching step "${id}" has no content step with a matching data-id.`);
        }
    });
    domStepIds.forEach((id) => {
        if (!graphSteps.has(id)) {
            throw new Error(`content step with data-id "${id}" is missing from branching.steps.`);
        }
    });

    graphSteps.forEach((step) => {
        step.next.forEach((edge) => {
            if (edge.to !== null && !graphSteps.has(edge.to)) {
                throw new Error(`branching step "${step.id}" points to unknown step "${edge.to}".`);
            }
        });
    });

    const reached = new Set<string>([start]);
    const queue = [start];
    while (queue.length > 0) {
        const node = queue.shift() as string;
        graphSteps.get(node)?.next.forEach((edge) => {
            if (edge.to !== null && !reached.has(edge.to)) {
                reached.add(edge.to);
                queue.push(edge.to);
            }
        });
    }
    graphSteps.forEach((_, id) => {
        if (!reached.has(id)) {
            throw new Error(`branching step "${id}" is not reachable from "${start}".`);
        }
    });

    const visiting = new Set<string>();
    const done = new Set<string>();
    const visit = (node: string): void => {
        if (done.has(node)) {
            return;
        }

        if (visiting.has(node)) {
            throw new Error(`branching graph has a cycle involving step "${node}".`);
        }

        visiting.add(node);
        graphSteps.get(node)?.next.forEach((edge) => {
            if (edge.to !== null) {
                visit(edge.to);
            }
        });
        visiting.delete(node);
        done.add(node);
    };
    visit(start);

    return { start, steps: graphSteps };
}

export function scanBranchFields(stepElements: Map<string, HTMLElement>): {
    fields: Map<string, BranchFieldEntry>;
    stepFields: Map<string, string[]>;
} {
    const fields = new Map<string, BranchFieldEntry>();
    const stepFields = new Map<string, string[]>();

    stepElements.forEach((stepEl, stepId) => {
        const controls = Array.from(stepEl.querySelectorAll("input, textarea, select"));
        const ids: string[] = [];

        controls.forEach((control) => {
            if (!isSupportedControl(control)) {
                throw new Error(
                    `branching mode only supports text inputs, textareas and single-select elements (step "${stepId}").`
                );
            }

            const fieldId = control.getAttribute("data-field-id");
            if (!fieldId) {
                throw new Error(`branching mode requires a unique data-field-id on every field (step "${stepId}").`);
            }

            if (fields.has(fieldId)) {
                throw new Error(`duplicate data-field-id "${fieldId}".`);
            }

            const el = control as WizardField;
            fields.set(fieldId, {
                id: fieldId,
                stepId,
                el,
                defaultValue: typeof el.value === "string" ? el.value : String(el.value ?? "")
            });
            ids.push(fieldId);
        });

        stepFields.set(stepId, ids);
    });

    return { fields, stepFields };
}

export function validateBranchFieldReferences(
    graph: BranchGraph,
    fields: Map<string, BranchFieldEntry>,
    stepFields: Map<string, string[]>
): void {
    graph.steps.forEach((step) => {
        step.dependsOn.forEach((dep) => {
            if (!fields.has(dep)) {
                throw new Error(`branching step "${step.id}" depends on unknown field "${dep}".`);
            }
        });

        (stepFields.get(step.id) ?? []).forEach((fieldId) => {
            if (!step.dependsOn.includes(fieldId)) {
                throw new Error(`branching step "${step.id}" must list its own field "${fieldId}" in dependsOn.`);
            }
        });

        step.next.forEach((edge) => {
            if (edge.when && !fields.has(edge.when.field)) {
                throw new Error(`branching step "${step.id}" has a when condition on unknown field "${edge.when.field}".`);
            }
        });
    });
}

export function computeBranchPath(graph: BranchGraph, getValue: (fieldId: string) => string): string[] {
    const path: string[] = [];
    const seen = new Set<string>();
    let node: string | null = graph.start;

    while (node !== null && !seen.has(node)) {
        seen.add(node);
        path.push(node);

        const step = graph.steps.get(node);
        if (!step) {
            break;
        }

        let next: string | null = null;
        for (const edge of step.next) {
            if (!edge.when) {
                next = edge.to;
                break;
            }

            if (getValue(edge.when.field) === edge.when.equals) {
                next = edge.to;
                break;
            }
        }
        node = next;
    }

    return path;
}
