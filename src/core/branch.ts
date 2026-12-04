import { INTERNAL_CLASSES } from "./defaults";
import { addClassFromSelector, addClassNames, selectorToClassName } from "./dom";
import { validateField } from "./validation";
import type {
    BranchCompletionReceipt,
    BranchDraftSnapshot,
    BranchEdge,
    BranchingConfig,
    BranchState,
    WizardField,
    WizardTrigger
} from "./types";
import type { Wizard } from "./wizard";

const TEXT_INPUT_TYPES = new Set([
    "text",
    "email",
    "password",
    "number",
    "tel",
    "url",
    "search",
    "date",
    "time",
    "datetime-local",
    "month",
    "week"
]);

interface BranchApiHost {
    getBranchState?: () => BranchState;
    getBranchValues?: () => Record<string, string>;
    exportBranchDraft?: () => BranchDraftSnapshot;
    importBranchDraft?: (snapshot: unknown) => boolean;
}

function isElementLike(value: unknown): value is Element {
    return typeof value === "object" && value !== null && typeof (value as Element).getAttribute === "function";
}

/**
 * Path-based branching controller.
 *
 * Identity is carried by `data-id` on content steps and globally unique
 * `data-field-id` on controls. Numeric DOM order never participates in path
 * computation, completion receipts or draft restoration.
 */
export class BranchController {
    readonly wizard: Wizard;
    readonly config: BranchingConfig;

    private readonly stepConfig = new Map<string, BranchingConfig["steps"][number]>();
    private readonly stepElements = new Map<string, HTMLElement>();
    private readonly fieldElements = new Map<string, WizardField>();
    private readonly fieldOwner = new Map<string, string>();
    private readonly fieldsByStep = new Map<string, WizardField[]>();
    private readonly lastValues = new Map<string, string>();

    path: string[] = [];
    currentId: string = "";
    receipts = new Map<string, BranchCompletionReceipt>();

    private root: HTMLElement | null = null;
    private fieldEventsBound = false;

    constructor(wizard: Wizard, config: BranchingConfig) {
        this.wizard = wizard;
        this.config = config;
        config.steps.forEach((step) => this.stepConfig.set(step.id, step));
    }

    private configError(reason: string): Error {
        return new Error(this.wizard.i18n.branch_config.replace("{reason}", reason));
    }

    private controlError(stepId: string, reason: string): Error {
        return new Error(this.wizard.i18n.branch_control.replace("{step}", stepId) + ` (${reason})`);
    }

    /** Pure configuration validation: shape, graph rules and edge references. */
    validateConfig(): void {
        const config = this.config as Partial<BranchingConfig> | null;
        if (!config || typeof config !== "object") {
            throw this.configError("branching config must be an object");
        }
        if (typeof config.start !== "string" || config.start.trim() === "") {
            throw this.configError("start must be a non-empty step id");
        }
        if (!Array.isArray(config.steps) || config.steps.length === 0) {
            throw this.configError("steps must be a non-empty array");
        }

        // First pass: validate step shape and collect the complete id set.
        const ids = new Set<string>();
        config.steps.forEach((step, stepIndex) => {
            if (!step || typeof step !== "object") {
                throw this.configError(`step ${stepIndex} must be an object`);
            }
            if (typeof step.id !== "string" || step.id.trim() === "") {
                throw this.configError(`step ${stepIndex} needs a non-empty id`);
            }
            if (ids.has(step.id)) {
                throw this.configError(`duplicate step id '${step.id}'`);
            }
            ids.add(step.id);

            if (!Array.isArray(step.dependsOn) || step.dependsOn.some((field) => typeof field !== "string" || field.trim() === "")) {
                throw this.configError(`step '${step.id}': dependsOn must be an array of field id strings`);
            }
            if (!Array.isArray(step.next) || step.next.length === 0) {
                throw this.configError(`step '${step.id}': next must be a non-empty edge array`);
            }
            step.next.forEach((edge, index) => {
                if (!edge || typeof edge !== "object") {
                    throw this.configError(`step '${step.id}': edge ${index} must be an object`);
                }
                if (edge.to !== null && (typeof edge.to !== "string" || edge.to.trim() === "")) {
                    throw this.configError(`step '${step.id}': edge ${index} needs 'to' as a step id or null`);
                }
                if (edge.when !== undefined) {
                    const when = edge.when;
                    if (!when || typeof when !== "object" || typeof when.field !== "string" || when.field.trim() === "" || typeof when.equals !== "string") {
                        throw this.configError(`step '${step.id}': edge ${index}.when needs {field, equals} strings`);
                    }
                }
            });
        });

        if (!ids.has(config.start)) {
            throw this.configError(`start step '${config.start}' is not declared in steps`);
        }

        // Second pass: cross references, edge ordering and default-edge rules.
        config.steps.forEach((step) => {
            let hasDefault = false;
            step.next.forEach((edge, index) => {
                if (edge.to !== null && !ids.has(edge.to)) {
                    throw this.configError(`step '${step.id}': edge ${index} references unknown step '${edge.to}'`);
                }
                if (!edge.when) {
                    hasDefault = true;
                    if (index !== step.next.length - 1) {
                        throw this.configError(`step '${step.id}': the default edge (without when) must be the last edge`);
                    }
                }
            });

            const hasRealEdge = step.next.some((edge) => edge.to !== null);
            if (hasRealEdge && !hasDefault) {
                throw this.configError(`step '${step.id}' is non-terminal and needs a default edge`);
            }
        });

        const graph = new Map<string, string[]>();
        config.steps.forEach((step) => {
            graph.set(
                step.id,
                step.next.filter((edge) => edge.to !== null).map((edge) => edge.to as string)
            );
        });

        // Cycle check over the whole graph.
        const color = new Map<string, 0 | 1 | 2>();
        const visit = (id: string): void => {
            color.set(id, 1);
            for (const target of graph.get(id) ?? []) {
                const state = color.get(target) ?? 0;
                if (state === 1) {
                    throw this.configError(`graph contains a cycle involving '${target}'`);
                }
                if (state === 0) {
                    visit(target);
                }
            }
            color.set(id, 2);
        };
        ids.forEach((id) => {
            if ((color.get(id) ?? 0) === 0) {
                visit(id);
            }
        });

        // Static reachability from start through every declared edge.
        const reachable = new Set<string>();
        const stack = [config.start];
        while (stack.length > 0) {
            const id = stack.pop() as string;
            if (reachable.has(id)) {
                continue;
            }
            reachable.add(id);
            for (const target of graph.get(id) ?? []) {
                if (!reachable.has(target)) {
                    stack.push(target);
                }
            }
        }
        ids.forEach((id) => {
            if (!reachable.has(id)) {
                throw this.configError(`step '${id}' is not statically reachable from start '${config.start}'`);
            }
        });
    }

    /**
     * Validates configuration against the live DOM and builds the identity
     * registries. Only reads the DOM; called before the wizard mutates it.
     */
    validateAndRegister(root: HTMLElement): void {
        this.root = root;
        this.validateConfig();

        const content = this.wizard.getContentElement(root);
        const stepElements = Array.from(content.querySelectorAll<HTMLElement>(this.wizard.wz_step));
        if (stepElements.length === 0) {
            throw new Error(this.wizard.i18n.empty_content);
        }

        const domStepIds = new Set<string>();
        stepElements.forEach((stepElement) => {
            const id = stepElement.getAttribute("data-id");
            if (!id || id.trim() === "") {
                throw this.configError("every content step needs a data-id matching a branching step id");
            }
            if (domStepIds.has(id)) {
                throw this.configError(`duplicate content step data-id '${id}'`);
            }
            domStepIds.add(id);
            this.stepElements.set(id, stepElement);
        });

        this.config.steps.forEach((step) => {
            if (!domStepIds.has(step.id)) {
                throw this.configError(`branching step '${step.id}' has no matching [data-id="${step.id}"] content step`);
            }
        });
        domStepIds.forEach((id) => {
            if (!this.stepConfig.has(id)) {
                throw this.configError(`content step '${id}' has no entry in branching.steps`);
            }
        });

        stepElements.forEach((stepElement) => {
            const stepId = stepElement.getAttribute("data-id") as string;
            const controls = Array.from(
                stepElement.querySelectorAll<HTMLElement>("input, textarea, select, button, output")
            );
            const fields: WizardField[] = [];

            controls.forEach((control) => {
                const tag = control.tagName;
                let supported = false;

                if (tag === "TEXTAREA") {
                    supported = true;
                } else if (tag === "SELECT") {
                    if (control.hasAttribute("multiple")) {
                        throw this.controlError(stepId, "only single-select <select> controls are supported");
                    }
                    supported = true;
                } else if (tag === "INPUT") {
                    const rawType = control.getAttribute("type") ?? (control as unknown as { type?: string }).type ?? "text";
                    if (TEXT_INPUT_TYPES.has(String(rawType).toLowerCase())) {
                        supported = true;
                    }
                }

                if (!supported) {
                    throw this.controlError(stepId, `unsupported form control <${tag.toLowerCase()}>`);
                }

                const fieldId = control.getAttribute("data-field-id");
                if (!fieldId || fieldId.trim() === "") {
                    throw this.controlError(stepId, "supported controls require a global unique data-field-id");
                }
                if (this.fieldElements.has(fieldId)) {
                    throw this.configError(`duplicate data-field-id '${fieldId}'`);
                }

                const field = control as unknown as WizardField;
                this.fieldElements.set(fieldId, field);
                this.fieldOwner.set(fieldId, stepId);
                this.lastValues.set(fieldId, this.readFieldValue(field));
                fields.push(field);
            });

            this.fieldsByStep.set(stepId, fields);
        });

        this.config.steps.forEach((step) => {
            step.dependsOn.forEach((fieldId) => {
                if (!this.fieldElements.has(fieldId)) {
                    throw this.configError(`step '${step.id}' dependsOn unknown field '${fieldId}'`);
                }
            });
            step.next.forEach((edge) => {
                if (edge.when && !this.fieldElements.has(edge.when.field)) {
                    throw this.configError(`step '${step.id}' edge references unknown field '${edge.when.field}'`);
                }
            });

            const ownFields = new Set(
                (this.fieldsByStep.get(step.id) ?? []).map((field) => field.getAttribute("data-field-id") as string)
            );
            ownFields.forEach((fieldId) => {
                if (!step.dependsOn.includes(fieldId)) {
                    throw this.configError(`step '${step.id}' dependsOn must include its own field '${fieldId}'`);
                }
            });
        });

        this.attachApi();
    }

    /** Wire the public branch API onto the wizard instance (branch mode only). */
    private attachApi(): void {
        const host = this.wizard as unknown as BranchApiHost;
        host.getBranchState = () => this.getState();
        host.getBranchValues = () => this.getValues();
        host.exportBranchDraft = () => this.exportDraft();
        host.importBranchDraft = (snapshot: unknown) => this.importDraft(snapshot);
    }

    /** Initial preparation after the wizard's structural decoration. */
    prepare(root: HTMLElement): void {
        this.root = root;
        this.path = this.computePath();
        this.currentId = this.path[0] ?? this.config.start;

        if (this.wizard.nav) {
            this.renderNav(root);
        }
        if (this.wizard.buttons) {
            this.wizard.setButtons();
        }
        this.attachFieldEvents(root);
        this.syncUI(root);
    }

    readFieldValue(field: WizardField): string {
        const value = (field as unknown as { value?: unknown }).value;
        return typeof value === "string" ? value : String(value ?? "");
    }

    private resolveRoot(): HTMLElement {
        return this.root ?? this.wizard.getRoot();
    }

    private valueOf(fieldId: string): string {
        const field = this.fieldElements.get(fieldId);
        return field ? this.readFieldValue(field) : "";
    }

    private selectEdge(step: BranchingConfig["steps"][number]): BranchEdge {
        for (const edge of step.next) {
            if (!edge.when) {
                return edge;
            }
            if (this.valueOf(edge.when.field) === edge.when.equals) {
                return edge;
            }
        }
        return step.next[step.next.length - 1];
    }

    /** Recompute the path from start using the current full-table values. */
    computePath(): string[] {
        const path = [this.config.start];
        const seen = new Set<string>([this.config.start]);
        let currentId = this.config.start;

        for (;;) {
            const step = this.stepConfig.get(currentId);
            if (!step) {
                break;
            }
            const edge = this.selectEdge(step);
            if (!edge || edge.to === null) {
                break;
            }
            if (seen.has(edge.to)) {
                break;
            }
            path.push(edge.to);
            seen.add(edge.to);
            currentId = edge.to;
        }

        return path;
    }

    completedPrefixCount(): number {
        let count = 0;
        while (count < this.path.length && this.receipts.has(this.path[count])) {
            count += 1;
        }
        return count;
    }

    /** First step without a valid consecutive completion receipt; last page when all done. */
    firstIncompleteId(): string {
        const prefixCount = this.completedPrefixCount();
        return this.path[Math.min(prefixCount, this.path.length - 1)] ?? this.config.start;
    }

    private navAllowedMaxIndex(): number {
        const prefixCount = this.completedPrefixCount();
        if (prefixCount >= this.path.length) {
            return this.path.length - 1;
        }
        return prefixCount;
    }

    /**
     * Recompute the path after a value change. When the path diverges, every
     * receipt from the first divergence onward on either side is dropped
     * (including a shared convergence step); the common prefix is untouched by
     * this pruning. Dependency invalidation has already run separately.
     */
    private recomputePathAndPrune(): boolean {
        const oldPath = this.path;
        const newPath = this.computePath();
        const changed = oldPath.length !== newPath.length || oldPath.some((id, index) => id !== newPath[index]);

        if (changed) {
            let divergence = 0;
            while (
                divergence < oldPath.length &&
                divergence < newPath.length &&
                oldPath[divergence] === newPath[divergence]
            ) {
                divergence += 1;
            }
            const commonPrefix = new Set(oldPath.slice(0, divergence));
            Array.from(this.receipts.keys()).forEach((stepId) => {
                if (!commonPrefix.has(stepId)) {
                    this.receipts.delete(stepId);
                }
            });
        }

        this.path = newPath;
        if (!newPath.includes(this.currentId)) {
            this.currentId = this.firstIncompleteId();
        }

        return changed;
    }

    private attachFieldEvents(root: HTMLElement): void {
        if (this.fieldEventsBound) {
            return;
        }
        const handle = (event: Event): void => this.onFieldEvent(event);
        root.addEventListener("input", handle);
        root.addEventListener("change", handle);
        this.fieldEventsBound = true;
    }

    private onFieldEvent(event: Event): void {
        const target = event.target;
        if (!isElementLike(target)) {
            return;
        }
        const fieldId = target.getAttribute("data-field-id");
        if (!fieldId || !this.fieldElements.has(fieldId)) {
            return;
        }

        const field = this.fieldElements.get(fieldId) as WizardField;
        const value = this.readFieldValue(field);
        if (value === this.lastValues.get(fieldId)) {
            // Repeated dispatch with an unchanged value must not clear receipts.
            return;
        }
        this.lastValues.set(fieldId, value);

        // Invalidate every completed page whose dependsOn lists this field.
        this.receipts.forEach((_receipt, stepId) => {
            const stepConfig = this.stepConfig.get(stepId);
            if (stepConfig && stepConfig.dependsOn.includes(fieldId)) {
                this.receipts.delete(stepId);
            }
        });

        this.recomputePathAndPrune();
        this.syncUI();
    }

    private isRequireIfMet(field: WizardField): boolean {
        const expression = field.getAttribute("data-require-if");
        if (!expression) {
            return false;
        }
        const separator = expression.indexOf(":");
        const dependencyId = separator === -1 ? expression : expression.slice(0, separator);
        const expectedValue = separator === -1 ? "" : expression.slice(separator + 1);

        const ownerStep = this.fieldOwner.get(dependencyId);
        if (!ownerStep || !this.path.includes(ownerStep)) {
            // Dependency lives on a branch that is not part of the current path.
            return false;
        }
        if (!this.fieldElements.has(dependencyId)) {
            return false;
        }
        return this.valueOf(dependencyId) === expectedValue;
    }

    validateStep(stepId: string): { error: boolean; target: WizardField[] } {
        const fields = this.fieldsByStep.get(stepId) ?? [];
        const target: WizardField[] = [];

        fields.forEach((field) => {
            let required = field.required || field.classList.contains("required") || field.classList.contains("on-active-required");
            if (this.isRequireIfMet(field)) {
                required = true;
            }

            const valid = validateField(field, required);
            if (!valid) {
                target.push(field);
                if (this.wizard.highlight) {
                    this.wizard.highlightElement(field, this.wizard.highlight_type.error);
                }
            }
        });

        return { error: target.length > 0, target };
    }

    private emitValidationError(target: WizardField[], id = "form_validation", message?: string): void {
        this.resolveRoot().dispatchEvent(
            new CustomEvent("wz.error", {
                bubbles: this.wizard.bubbles,
                detail: {
                    id,
                    msg: message ?? this.wizard.i18n.form_validation,
                    target
                }
            })
        );
    }

    private recordCompletion(stepId: string): void {
        const stepConfig = this.stepConfig.get(stepId);
        if (!stepConfig) {
            return;
        }
        const index = this.path.indexOf(stepId);
        const prefix = this.path.slice(0, index + 1);
        const dependencies: Record<string, string> = {};
        stepConfig.dependsOn.forEach((fieldId) => {
            dependencies[fieldId] = this.valueOf(fieldId);
        });
        this.receipts.set(stepId, { prefix, dependencies });
    }

    private receiptMatches(stepId: string, receipt: BranchCompletionReceipt): boolean {
        const index = this.path.indexOf(stepId);
        if (index === -1) {
            return false;
        }
        const expectedPrefix = this.path.slice(0, index + 1);
        if (receipt.prefix.length !== expectedPrefix.length || receipt.prefix.some((id, i) => id !== expectedPrefix[i])) {
            return false;
        }
        const stepConfig = this.stepConfig.get(stepId);
        if (!stepConfig) {
            return false;
        }
        for (const fieldId of stepConfig.dependsOn) {
            if (receipt.dependencies[fieldId] !== this.valueOf(fieldId)) {
                return false;
            }
        }
        return true;
    }

    /** Click routing for the wizard's delegated button/nav listeners. */
    handleClick(element: HTMLElement): void {
        const finishClass = selectorToClassName(this.wizard.wz_finish);
        const prevClass = selectorToClassName(this.wizard.wz_prev);
        const nextClass = selectorToClassName(this.wizard.wz_next);

        if (finishClass && element.classList.contains(finishClass)) {
            this.finish();
            return;
        }

        const navStepId = element.getAttribute("data-step-id");
        if (navStepId !== null) {
            this.handleNavClick(navStepId);
            return;
        }

        if (prevClass && element.classList.contains(prevClass)) {
            this.goPrev();
            return;
        }
        if (nextClass && element.classList.contains(nextClass)) {
            void this.goNext();
        }
    }

    async goNext(): Promise<void> {
        const root = this.resolveRoot();
        const currentIndex = this.path.indexOf(this.currentId);
        if (currentIndex === -1) {
            this.currentId = this.path[0] ?? this.config.start;
        }
        const index = this.path.indexOf(this.currentId);
        if (index >= this.path.length - 1) {
            // The last page is completed by the Finish action.
            return;
        }

        const result = this.validateStep(this.currentId);
        if (result.error) {
            this.emitValidationError(result.target);
            return;
        }

        this.recordCompletion(this.currentId);
        this.wizard.dispatchStepEvent("next", root);
        this.currentId = this.path[index + 1];
        this.syncUI(root);
    }

    goPrev(targetId?: string): void {
        const root = this.resolveRoot();
        const currentIndex = this.path.indexOf(this.currentId);
        if (currentIndex <= 0 && targetId === undefined) {
            return;
        }

        let destinationId: string;
        let trigger: WizardTrigger = "prev";
        if (targetId !== undefined) {
            destinationId = targetId;
            trigger = "nav.backward";
        } else {
            destinationId = this.path[currentIndex - 1];
        }

        const destinationIndex = this.path.indexOf(destinationId);
        if (destinationIndex === -1 || destinationIndex >= currentIndex) {
            return;
        }

        this.wizard.dispatchStepEvent(trigger, root);
        this.currentId = destinationId;
        this.syncUI(root);
    }

    private handleNavClick(navStepId: string): void {
        const root = this.resolveRoot();
        const fromIndex = this.path.indexOf(this.currentId);
        const toIndex = this.path.indexOf(navStepId);
        if (toIndex === -1 || toIndex === fromIndex) {
            return;
        }

        if (toIndex < fromIndex) {
            this.goPrev(navStepId);
            return;
        }

        // Forward navigation may only reach the completed prefix plus the first
        // unfinished step; clicks past a hole clamp to that frontier.
        const allowedMax = this.navAllowedMaxIndex();
        const destinationIndex = Math.min(toIndex, allowedMax);
        const destinationId = this.path[destinationIndex];
        if (destinationId === this.currentId) {
            this.syncUI(root);
            return;
        }

        this.wizard.dispatchStepEvent("nav.forward", root);
        this.currentId = destinationId;
        this.syncUI(root);
    }

    /** Finish: validate the whole current path and require completion of prefix pages. */
    finish(): void {
        const root = this.resolveRoot();
        if (this.path.length === 0) {
            return;
        }

        const invalidTargets: WizardField[] = [];
        this.path.forEach((stepId) => {
            const result = this.validateStep(stepId);
            if (result.error) {
                invalidTargets.push(...result.target);
            }
        });

        if (invalidTargets.length > 0) {
            this.emitValidationError(invalidTargets);
            return;
        }

        const lastId = this.path[this.path.length - 1];
        for (const stepId of this.path.slice(0, -1)) {
            const receipt = this.receipts.get(stepId);
            if (!receipt || !this.receiptMatches(stepId, receipt)) {
                this.emitValidationError([], "branch_completion", this.wizard.i18n.form_validation);
                return;
            }
        }

        // The last page may be validated and completed by this Finish action.
        this.recordCompletion(lastId);

        const values = this.getValues();
        root.dispatchEvent(
            new CustomEvent<{ values: Record<string, string> }>("wz.form.submit", {
                bubbles: this.wizard.bubbles,
                detail: { values }
            })
        );

        this.syncUI(root);
    }

    getState(): BranchState {
        return {
            path: [...this.path],
            current: this.currentId,
            completed: this.path.filter((stepId) => this.receipts.has(stepId))
        };
    }

    /** Field-id -> string value for controls owned by steps on the current path. */
    getValues(): Record<string, string> {
        const values: Record<string, string> = {};
        this.path.forEach((stepId) => {
            (this.fieldsByStep.get(stepId) ?? []).forEach((field) => {
                const fieldId = field.getAttribute("data-field-id") as string;
                values[fieldId] = this.readFieldValue(field);
            });
        });
        return values;
    }

    exportDraft(): BranchDraftSnapshot {
        const values: Record<string, string> = {};
        this.fieldElements.forEach((field, fieldId) => {
            values[fieldId] = this.readFieldValue(field);
        });

        const completed: Record<string, BranchCompletionReceipt> = {};
        this.receipts.forEach((receipt, stepId) => {
            completed[stepId] = {
                prefix: [...receipt.prefix],
                dependencies: { ...receipt.dependencies }
            };
        });

        return {
            version: 1,
            values,
            current: this.currentId,
            completed
        };
    }

    /**
     * Validates the snapshot gate first (format, complete identity set, value
     * types). Any failure returns false without touching DOM values, current
     * position or completion state.
     */
    importDraft(snapshot: unknown): boolean {
        const parsed = this.parseSnapshot(snapshot);
        if (!parsed) {
            return false;
        }

        // Restore values directly by field id; never dispatch input/change.
        Object.keys(parsed.values).forEach((fieldId) => {
            const field = this.fieldElements.get(fieldId);
            if (field) {
                field.value = parsed.values[fieldId];
                this.lastValues.set(fieldId, parsed.values[fieldId]);
            }
        });

        const restoredReceipts = new Map<string, BranchCompletionReceipt>();
        Object.keys(parsed.completed).forEach((stepId) => {
            const receipt = parsed.completed[stepId];
            restoredReceipts.set(stepId, {
                prefix: [...receipt.prefix],
                dependencies: { ...receipt.dependencies }
            });
        });
        this.receipts = restoredReceipts;

        // Path is recomputed from restored values; snapshot indices are never trusted.
        this.path = this.computePath();

        Array.from(this.receipts.keys()).forEach((stepId) => {
            const receipt = this.receipts.get(stepId) as BranchCompletionReceipt;
            const semanticMatch = this.receiptMatches(stepId, receipt) && this.validateStep(stepId).error === false;
            if (!semanticMatch) {
                this.receipts.delete(stepId);
            }
        });

        if (this.path.includes(parsed.current)) {
            this.currentId = parsed.current;
        } else {
            this.currentId = this.firstIncompleteId();
        }

        this.syncUI();
        return true;
    }

    private parseSnapshot(snapshot: unknown): BranchDraftSnapshot | null {
        if (!snapshot || typeof snapshot !== "object") {
            return null;
        }
        const candidate = snapshot as Partial<BranchDraftSnapshot> & Record<string, unknown>;

        if (candidate.version !== 1) {
            return null;
        }
        if (!candidate.values || typeof candidate.values !== "object" || Array.isArray(candidate.values)) {
            return null;
        }
        if (typeof candidate.current !== "string" || !this.stepElements.has(candidate.current)) {
            return null;
        }
        if (!candidate.completed || typeof candidate.completed !== "object" || Array.isArray(candidate.completed)) {
            return null;
        }

        const values = candidate.values as Record<string, unknown>;
        const valueKeys = Object.keys(values);
        const fieldIds = Array.from(this.fieldElements.keys());
        if (valueKeys.length !== fieldIds.length) {
            return null;
        }
        for (const fieldId of fieldIds) {
            if (!Object.prototype.hasOwnProperty.call(values, fieldId)) {
                return null;
            }
            if (typeof values[fieldId] !== "string") {
                return null;
            }
        }
        for (const key of valueKeys) {
            if (!this.fieldElements.has(key)) {
                return null;
            }
        }

        const completed = candidate.completed as Record<string, unknown>;
        for (const [stepId, rawReceipt] of Object.entries(completed)) {
            if (!this.stepElements.has(stepId)) {
                return null;
            }
            if (!rawReceipt || typeof rawReceipt !== "object") {
                return null;
            }
            const receipt = rawReceipt as Partial<BranchCompletionReceipt>;
            if (!Array.isArray(receipt.prefix) || receipt.prefix.length === 0) {
                return null;
            }
            if (receipt.prefix.some((id) => typeof id !== "string" || !this.stepElements.has(id))) {
                return null;
            }
            if (receipt.prefix[receipt.prefix.length - 1] !== stepId) {
                return null;
            }
            if (!receipt.dependencies || typeof receipt.dependencies !== "object" || Array.isArray(receipt.dependencies)) {
                return null;
            }
            const dependencies = receipt.dependencies as Record<string, unknown>;
            for (const [fieldId, value] of Object.entries(dependencies)) {
                if (!this.fieldElements.has(fieldId) || typeof value !== "string") {
                    return null;
                }
            }
        }

        return snapshot as BranchDraftSnapshot;
    }

    resetView(): void {
        this.path = this.computePath();
        this.currentId = this.path[0] ?? this.config.start;
        this.syncUI();
    }

    private renderNav(root: HTMLElement): void {
        const existing = root.querySelector<HTMLElement>(this.wizard.wz_nav);
        if (existing) {
            existing.remove();
        }

        const nav = document.createElement("aside");
        addClassNames(nav, [INTERNAL_CLASSES.nav]);
        addClassFromSelector(nav, this.wizard.wz_nav);

        this.path.forEach((stepId, index) => {
            const stepElement = this.stepElements.get(stepId);
            const navStep = document.createElement("div");

            addClassNames(navStep, [INTERNAL_CLASSES.step]);
            addClassFromSelector(navStep, this.wizard.wz_step);
            navStep.setAttribute("data-step-id", stepId);
            navStep.setAttribute("data-wz-step", String(index));
            navStep.style.setProperty("--wizard-step-index", String(index));
            if (this.wizard.navigation === "buttons") {
                navStep.classList.add("nav-buttons");
            }

            const dot = document.createElement("span");
            dot.classList.add("dot");
            const titleLabel = document.createElement("span");
            titleLabel.textContent = stepElement?.getAttribute("data-wz-title") || `${this.wizard.i18n.title} ${index + 1}`;

            navStep.append(dot, titleLabel);
            nav.appendChild(navStep);
        });

        root.prepend(nav);
    }

    private syncNavStates(root: HTMLElement): void {
        const navigation = root.querySelector<HTMLElement>(this.wizard.wz_nav);
        if (!navigation) {
            return;
        }
        const navSteps = Array.from(navigation.querySelectorAll<HTMLElement>(`${this.wizard.wz_step}`));
        const allowedMax = this.navAllowedMaxIndex();

        navSteps.forEach((navStep, index) => {
            const stepId = navStep.getAttribute("data-step-id");
            navStep.classList.toggle("active", stepId === this.currentId);
            navStep.classList.toggle("is-completed", stepId !== null && this.receipts.has(stepId));
            const locked = index > allowedMax;
            navStep.classList.toggle("nav-locked", locked);
            if (locked) {
                navStep.setAttribute("aria-disabled", "true");
                navStep.setAttribute("data-locked", "true");
            } else {
                navStep.removeAttribute("aria-disabled");
                navStep.removeAttribute("data-locked");
            }
        });
    }

    private syncButtons(root: HTMLElement): void {
        const buttons = root.querySelector<HTMLElement>(this.wizard.wz_buttons);
        if (!buttons) {
            return;
        }
        const prevButton = buttons.querySelector<HTMLButtonElement>(`${this.wizard.wz_button}${this.wizard.wz_prev}`);
        const nextButton = buttons.querySelector<HTMLButtonElement>(`${this.wizard.wz_button}${this.wizard.wz_next}`);
        const finishButton = buttons.querySelector<HTMLButtonElement>(`${this.wizard.wz_button}${this.wizard.wz_finish}`);
        if (!prevButton || !nextButton || !finishButton) {
            return;
        }

        const index = this.path.indexOf(this.currentId);
        const isLast = index === this.path.length - 1;

        prevButton.toggleAttribute("disabled", index <= 0);
        if (isLast) {
            nextButton.setAttribute("disabled", "true");
        } else {
            nextButton.removeAttribute("disabled");
        }
        finishButton.style.display = isLast ? "block" : "none";
    }

    syncUI(root?: HTMLElement): void {
        const wizardRoot = root ?? this.resolveRoot();
        if (this.path.length === 0) {
            return;
        }
        if (!this.path.includes(this.currentId)) {
            this.currentId = this.firstIncompleteId();
        }

        this.stepElements.forEach((stepElement, stepId) => {
            stepElement.classList.toggle("active", stepId === this.currentId);
        });

        if (this.wizard.nav) {
            // Rebuild so the nav always mirrors the freshly computed path, then
            // apply completion/lock states.
            this.renderNav(wizardRoot);
            this.syncNavStates(wizardRoot);
        }
        this.syncButtons(wizardRoot);
    }
}
