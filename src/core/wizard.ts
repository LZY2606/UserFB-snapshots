import { DEFAULT_OPTIONS, INTERNAL_CLASSES, createOptions } from "./defaults";
import {
    buildBranchGraph,
    computeBranchPath,
    scanBranchFields,
    validateBranchFieldReferences
} from "./branch";
import type { BranchFieldEntry, BranchGraph } from "./branch";
import {
    addClassFromSelector,
    addClassNames,
    clampStep,
    getButtonStyleClasses,
    selectorToClassName,
    toggleActiveStep
} from "./dom";
import { validateFields } from "./validation";
import type {
    BeforeStepChangeContext,
    BranchCompletionRecord,
    BranchDraft,
    BranchState,
    ResolvedWizardOptions,
    ValidationResult,
    WizardBranchSubmitDetail,
    WizardErrorDetail,
    WizardField,
    WizardPendingDetail,
    WizardPendingDoneDetail,
    WizardPendingErrorDetail,
    WizardOptions,
    WizardReadyDetail,
    WizardTrigger,
    WizardUpdateDetail
} from "./types";

interface BranchRuntime {
    graph: BranchGraph;
    stepElements: Map<string, HTMLElement>;
    fields: Map<string, BranchFieldEntry>;
    stepFields: Map<string, string[]>;
    completed: Map<string, BranchCompletionRecord>;
    current: string;
    path: string[];
    lastValues: Map<string, string>;
    fieldEventsBound: boolean;
}

class Wizard implements ResolvedWizardOptions {
    options: ResolvedWizardOptions;
    wz_class!: string;
    wz_nav!: string;
    wz_ori!: string;
    wz_nav_style!: string;
    wz_content!: string;
    wz_buttons!: string;
    wz_button!: string;
    wz_button_style!: string;
    wz_step!: string;
    wz_form!: string;
    wz_next!: string;
    wz_prev!: string;
    wz_finish!: string;
    wz_highlight!: string;
    bubbles!: boolean;
    nav!: boolean;
    buttons!: boolean;
    highlight!: boolean;
    current_step!: number;
    steps!: number;
    highlight_time!: number;
    navigation!: ResolvedWizardOptions["navigation"];
    next!: string;
    prev!: string;
    finish!: string;
    before_step_change!: ResolvedWizardOptions["before_step_change"];
    branching!: ResolvedWizardOptions["branching"];
    highlight_type!: ResolvedWizardOptions["highlight_type"];
    i18n!: ResolvedWizardOptions["i18n"];
    last_step: number;
    form: boolean;
    locked: boolean;
    pending: boolean;
    locked_step: number | null;
    root: HTMLElement | null;
    navEventsBound: boolean;
    buttonEventsBound: boolean;
    branch: BranchRuntime | null;
    getBranchState?: () => BranchState;
    getBranchValues?: () => Record<string, string>;
    exportBranchDraft?: () => BranchDraft;
    importBranchDraft?: (snapshot: unknown) => boolean;

    constructor(args: WizardOptions = {}) {
        this.options = createOptions(args);
        Object.assign(this, this.options, {
            last_step: this.options.current_step,
            form: false,
            locked: false,
            pending: false,
            locked_step: null,
            root: null,
            navEventsBound: false,
            buttonEventsBound: false
        });
        this.last_step = this.options.current_step;
        this.form = false;
        this.locked = false;
        this.pending = false;
        this.locked_step = null;
        this.root = null;
        this.navEventsBound = false;
        this.buttonEventsBound = false;
        this.branch = null;

        if (this.options.branching) {
            this.getBranchState = () => this.branchStateSnapshot();
            this.getBranchValues = () => this.branchValuesSnapshot();
            this.exportBranchDraft = () => this.branchDraftSnapshot();
            this.importBranchDraft = (snapshot: unknown) => this.restoreBranchDraft(snapshot);
        }
    }

    init(): void {
        const wizardRoot = document.querySelector<HTMLElement>(this.wz_class);
        if (!wizardRoot) {
            throw new Error(this.i18n.empty_wz);
        }

        if (wizardRoot.getAttribute("data-wz-load") === "true") {
            throw new Error(this.i18n.already_defined);
        }

        if (!this.buttons && !this.nav) {
            throw new Error(this.i18n.no_nav);
        }

        if (this.options.branching) {
            if (this.before_step_change) {
                throw new Error("branching mode does not support before_step_change.");
            }
            this.setupBranch(wizardRoot);
        }

        this.root = wizardRoot;
        this.form = wizardRoot.tagName === "FORM";

        this.decorateStructuralClasses(wizardRoot);
        wizardRoot.classList.add(this.wz_ori.replace(".", ""));
        this.checkAndPrepare(wizardRoot);
        this.bindEvents();

        wizardRoot.style.display = wizardRoot.classList.contains("vertical") ? "flex" : "block";
        wizardRoot.setAttribute("data-wz-load", "true");

        document.dispatchEvent(new CustomEvent<WizardReadyDetail>("wz.ready", {
            bubbles: this.bubbles,
            detail: {
                target: this.wz_class,
                elem: wizardRoot
            }
        }));
    }

    update(): void {
        const wizardRoot = this.getRoot();
        if (wizardRoot.getAttribute("data-wz-load") !== "true") {
            throw new Error(this.i18n.empty_wz);
        }

        this.decorateStructuralClasses(wizardRoot);
        this.checkAndPrepare(wizardRoot);
        wizardRoot.dispatchEvent(new CustomEvent<WizardUpdateDetail>("wz.update", {
            bubbles: this.bubbles,
            detail: {
                target: this.wz_class,
                elem: wizardRoot
            }
        }));
    }

    reset(): void {
        const wizardRoot = this.getRoot();
        if (this.branch) {
            const branch = this.branch;
            branch.fields.forEach((entry, fieldId) => {
                entry.el.value = entry.defaultValue;
                branch.lastValues.set(fieldId, entry.defaultValue);
            });
            branch.completed.clear();
            branch.path = this.computeCurrentBranchPath();
            branch.current = branch.path[0];
            this.syncUI(wizardRoot);
            wizardRoot.dispatchEvent(new Event("wz.reset", {
                bubbles: this.bubbles
            }));
            return;
        }

        this.setCurrentStep(0);
        this.syncUI(wizardRoot);
        wizardRoot.dispatchEvent(new Event("wz.reset", {
            bubbles: this.bubbles
        }));
    }

    lock(): void {
        this.locked = true;
        this.locked_step = this.getCurrentStep();
    }

    unlock(): void {
        const wizardRoot = this.getRoot();
        this.locked = false;
        this.locked_step = null;
        wizardRoot.dispatchEvent(new Event("wz.unlock", {
            bubbles: this.bubbles
        }));
    }

    updateToForm(): void {
        const wizardRoot = this.getRoot();
        const wizardContent = this.getContentElement(wizardRoot);

        if (wizardContent.tagName !== "FORM") {
            const wizardContentClass = wizardContent.getAttribute("class") ?? "";
            const wizardContentMarkup = wizardContent.innerHTML;

            wizardContent.remove();

            const form = document.createElement("form");
            form.setAttribute("method", "POST");
            form.setAttribute("class", `${wizardContentClass} ${this.wz_form.replace(".", "")}`.trim());
            form.innerHTML = wizardContentMarkup;
            wizardRoot.appendChild(form);
            this.form = true;
            this.decorateStructuralClasses(wizardRoot);
        }
    }

    checkForm(): ValidationResult {
        if (this.branch) {
            return this.checkBranchStep(this.branch.current, true);
        }

        const wizardContent = this.getContentElement(this.getRoot());
        const steps = Array.from(wizardContent.querySelectorAll<HTMLElement>(this.wz_step));
        const activeStep = steps[this.getCurrentStep()];

        if (!activeStep) {
            return { error: false, target: [] };
        }

        const fields = Array.from(activeStep.querySelectorAll<WizardField>("input, textarea, select"));
        if (fields.length === 0) {
            return { error: false, target: [] };
        }

        return validateFields(wizardContent, fields, {
            highlight: this.highlight,
            highlight_type: this.highlight_type,
            highlightElement: this.highlightElement.bind(this)
        });
    }

    setNav(wizardRoot: HTMLElement): void {
        if (this.branch) {
            this.setNavBranch(wizardRoot);
            return;
        }

        let navigation = wizardRoot.querySelector<HTMLElement>(this.wz_nav);
        if (navigation && this.nav) {
            navigation.remove();
            navigation = null;
        }

        if (!navigation && this.nav) {
            const wizardContent = this.getContentElement(wizardRoot);
            const steps = Array.from(wizardContent.querySelectorAll<HTMLElement>(this.wz_step));
            const nav = document.createElement("aside");

            addClassNames(nav, [INTERNAL_CLASSES.nav]);
            addClassFromSelector(nav, this.wz_nav);

            steps.forEach((step, index) => {
                const navStep = document.createElement("div");
                const title = step.getAttribute("data-wz-title") || `${this.i18n.title} ${index + 1}`;

                addClassNames(navStep, [INTERNAL_CLASSES.step]);
                addClassFromSelector(navStep, this.wz_step);
                navStep.setAttribute("data-wz-step", String(index));
                navStep.style.setProperty("--wizard-step-index", String(index));

                if (this.navigation === "buttons") {
                    navStep.classList.add("nav-buttons");
                }

                const dot = document.createElement("span");
                dot.classList.add("dot");
                navStep.appendChild(dot);

                const titleLabel = document.createElement("span");
                titleLabel.textContent = title;
                navStep.appendChild(titleLabel);

                nav.appendChild(navStep);
            });

            wizardRoot.prepend(nav);
        }
    }

    setButtons(): void {
        const wizardRoot = this.getRoot();
        let buttonContainer = wizardRoot.querySelector<HTMLElement>(this.wz_buttons);

        if (buttonContainer && this.buttons) {
            buttonContainer.remove();
            buttonContainer = null;
        }

        if (!buttonContainer && this.buttons) {
            const buttons = document.createElement("aside");
            const buttonStyleClasses = getButtonStyleClasses(this.wz_button_style);

            addClassNames(buttons, [INTERNAL_CLASSES.buttons]);
            addClassFromSelector(buttons, this.wz_buttons);

            const prevButton = this.createButton(this.prev, [
                INTERNAL_CLASSES.button,
                INTERNAL_CLASSES.prev,
                ...buttonStyleClasses
            ], [this.wz_button, this.wz_prev]);
            if (this.navigation === "nav") {
                prevButton.style.display = "none";
            }

            const nextButton = this.createButton(this.next, [
                INTERNAL_CLASSES.button,
                INTERNAL_CLASSES.next,
                ...buttonStyleClasses
            ], [this.wz_button, this.wz_next]);
            if (this.navigation === "nav") {
                nextButton.style.display = "none";
            }

            const finishButton = this.createButton(this.finish, [
                INTERNAL_CLASSES.button,
                INTERNAL_CLASSES.finish,
                ...buttonStyleClasses
            ], [this.wz_button, this.wz_finish]);

            buttons.append(prevButton, nextButton, finishButton);
            wizardRoot.appendChild(buttons);
            this.checkButtons(nextButton, prevButton, finishButton);
        }
    }

    checkButtons(nextButton: HTMLButtonElement, prevButton: HTMLButtonElement, finishButton: HTMLButtonElement): void {
        if (this.branch) {
            const branch = this.branch;
            const currentIndex = branch.path.indexOf(branch.current);

            prevButton.toggleAttribute("disabled", currentIndex <= 0);

            if (currentIndex >= branch.path.length - 1) {
                nextButton.setAttribute("disabled", "true");
                finishButton.style.display = "block";
            } else {
                finishButton.style.display = "none";
                nextButton.removeAttribute("disabled");
            }
            return;
        }

        const currentStep = this.getCurrentStep();
        const finalStep = this.steps - 1;

        prevButton.toggleAttribute("disabled", currentStep === 0);

        if (currentStep === finalStep) {
            nextButton.setAttribute("disabled", "true");
            finishButton.style.display = "block";
        } else {
            finishButton.style.display = "none";
            nextButton.removeAttribute("disabled");
        }
    }

    checkAndPrepare(wizardRoot: HTMLElement): void {
        if (this.branch) {
            this.checkAndPrepareBranch(wizardRoot);
            return;
        }

        this.setNav(wizardRoot);

        const wizardContent = this.getContentElement(wizardRoot);
        const contentSteps = Array.from(wizardContent.querySelectorAll<HTMLElement>(this.wz_step));
        if (contentSteps.length === 0) {
            throw new Error(this.i18n.empty_content);
        }

        let navigation: HTMLElement | null = null;
        let navigationSteps: HTMLElement[] = [];
        if (this.nav) {
            navigation = wizardRoot.querySelector<HTMLElement>(this.wz_nav);
            if (!navigation) {
                throw new Error(this.i18n.empty_nav);
            }

            navigationSteps = Array.from(navigation.querySelectorAll<HTMLElement>(this.wz_step));
            if (navigationSteps.length === 0) {
                throw new Error(this.i18n.empty_nav);
            }

            if (navigationSteps.length !== contentSteps.length) {
                throw new Error(this.i18n.diff_steps);
            }
        }

        this.steps = contentSteps.length;
        this.normalizeCurrentStep();

        contentSteps.forEach((step, index) => {
            step.setAttribute("data-wz-step", String(index));
            if (this.nav && navigationSteps[index]) {
                navigationSteps[index].setAttribute("data-wz-step", String(index));
                navigationSteps[index].style.setProperty("--wizard-step-index", String(index));
            }
        });

        if (this.nav && navigation) {
            navigation.classList.add(this.wz_nav_style);
        }

        this.setButtons();
        this.syncUI(wizardRoot);
    }

    async onClick(element: HTMLElement): Promise<void> {
        if (this.branch) {
            await this.onClickBranch(element);
            return;
        }

        const wizardRoot = this.getRoot();
        if (this.pending) {
            return;
        }

        if (this.locked && this.locked_step === this.getCurrentStep()) {
            wizardRoot.dispatchEvent(new Event("wz.lock", {
                bubbles: this.bubbles
            }));
            return;
        }

        const parent = element.closest<HTMLElement>(this.wz_class) ?? wizardRoot;
        const isButton = element.classList.contains(selectorToClassName(this.wz_button) ?? "");
        const isNavigationStep = element.classList.contains(selectorToClassName(this.wz_step) ?? "");

        const step = element.getAttribute("data-wz-step");
        let nextStep = step !== null ? parseInt(step, 10) : this.getCurrentStep();
        let trigger: WizardTrigger | null = null;

        if (isButton) {
            if (element.classList.contains(selectorToClassName(this.wz_prev) ?? "")) {
                nextStep -= 1;
                trigger = "prev";
            } else if (element.classList.contains(selectorToClassName(this.wz_next) ?? "")) {
                nextStep += 1;
                trigger = "next";
            }
        }

        const movingForward = nextStep > this.getCurrentStep();
        if (isNavigationStep) {
            if (movingForward) {
                trigger = "nav.forward";
            } else if (nextStep < this.getCurrentStep()) {
                trigger = "nav.backward";
            }
        }

        if (this.form && this.navigation !== "buttons" && movingForward && nextStep !== this.getCurrentStep() + 1) {
            nextStep = nextStep >= this.last_step ? this.last_step : this.getCurrentStep() + 1;
        }

        if (this.form) {
            const checkForm = this.checkForm();
            if (checkForm.error) {
                if (movingForward) {
                    wizardRoot.dispatchEvent(new CustomEvent<WizardErrorDetail>("wz.error", {
                        bubbles: this.bubbles,
                        detail: {
                            id: "form_validation",
                            msg: this.i18n.form_validation,
                            target: checkForm.target
                        }
                    }));
                }

                this.last_step = this.getCurrentStep();
                if (this.getCurrentStep() < nextStep) {
                    return;
                }
            }
        }

        if (movingForward && trigger) {
            const shouldProceed = await this.runBeforeStepChange(nextStep, trigger, wizardRoot);
            if (!shouldProceed) {
                return;
            }
        }

        if (trigger) {
            this.dispatchStepEvent(trigger, wizardRoot);
        }

        this.setCurrentStep(nextStep);
        this.syncUI(parent);
    }

    onClickFinish(): void {
        if (this.branch) {
            this.onClickFinishBranch();
            return;
        }

        const wizardRoot = this.getRoot();
        if (this.form) {
            const checkForm = this.checkForm();
            if (!checkForm.error) {
                wizardRoot.dispatchEvent(new Event("wz.form.submit", {
                    bubbles: this.bubbles
                }));
            }
            return;
        }

        wizardRoot.dispatchEvent(new Event("wz.end", {
            bubbles: this.bubbles
        }));
    }

    setCurrentStep(step: number): void {
        this.current_step = this.setStep(step);
    }

    getCurrentStep(): number {
        return this.current_step;
    }

    setStep(step: number): number {
        const totalSteps = this.steps || this.getTotalSteps();
        const currentStep = clampStep(Number(step), totalSteps);
        this.last_step = Math.max(currentStep, clampStep(this.last_step, totalSteps));
        return currentStep;
    }

    setNavEvent(): void {
        const wizardRoot = this.getRoot();
        wizardRoot.addEventListener("click", (event) => {
            if (!(event.target instanceof Element)) {
                return;
            }

            const target = event.target.closest<HTMLElement>(`${this.wz_nav} ${this.wz_step}`);
            if (target) {
                event.preventDefault();
                void this.onClick(target);
            }
        });
        this.navEventsBound = true;
    }

    setBtnEvent(): void {
        const wizardRoot = this.getRoot();
        wizardRoot.addEventListener("click", (event) => {
            if (!(event.target instanceof Element)) {
                return;
            }

            const target = event.target.closest<HTMLElement>(`${this.wz_buttons} ${this.wz_button}`);
            if (target) {
                event.preventDefault();
                if (target.classList.contains(selectorToClassName(this.wz_finish) ?? "")) {
                    this.onClickFinish();
                } else {
                    void this.onClick(target);
                }
            }
        });
        this.buttonEventsBound = true;
    }

    highlightElement(element: WizardField, type: string): void {
        const customHighlightClass = selectorToClassName(this.wz_highlight);
        const classes = [INTERNAL_CLASSES.highlight, customHighlightClass, type].filter(Boolean) as string[];

        element.classList.add(...classes);
        setTimeout(() => {
            element.classList.remove(...classes);
        }, this.highlight_time);
    }

    bindEvents(): void {
        switch (this.navigation) {
            case "all":
            case "nav":
                if (!this.navEventsBound) {
                    this.setNavEvent();
                }
                if (!this.buttonEventsBound) {
                    this.setBtnEvent();
                }
                break;
            case "buttons":
                if (!this.buttonEventsBound) {
                    this.setBtnEvent();
                }
                break;
            default:
                break;
        }

        if (this.branch && !this.branch.fieldEventsBound) {
            this.setBranchFieldEvents();
        }
    }

    createButton(text: string, internalClasses: string[], selectorClasses: string[]): HTMLButtonElement {
        const button = document.createElement("button");
        button.type = "button";
        button.textContent = text;
        addClassNames(button, internalClasses);
        selectorClasses.forEach((selector) => addClassFromSelector(button, selector));
        return button;
    }

    decorateStructuralClasses(wizardRoot: HTMLElement): void {
        addClassNames(wizardRoot, [INTERNAL_CLASSES.root]);

        const wizardContent = wizardRoot.querySelector<HTMLElement>(this.wz_content);
        if (wizardContent) {
            addClassNames(wizardContent, [INTERNAL_CLASSES.content]);
        }

        const navigation = wizardRoot.querySelector<HTMLElement>(this.wz_nav);
        if (navigation) {
            addClassNames(navigation, [INTERNAL_CLASSES.nav]);
        }

        wizardRoot.querySelectorAll<HTMLElement>(this.wz_step).forEach((step) => {
            addClassNames(step, [INTERNAL_CLASSES.step]);
        });

        const buttons = wizardRoot.querySelector<HTMLElement>(this.wz_buttons);
        if (buttons) {
            addClassNames(buttons, [INTERNAL_CLASSES.buttons]);
        }

        wizardRoot.querySelectorAll<HTMLElement>(`${this.wz_buttons} ${this.wz_button}`).forEach((button) => {
            addClassNames(button, [INTERNAL_CLASSES.button]);
        });
    }

    getRoot(): HTMLElement {
        if (this.root && this.root.isConnected) {
            return this.root;
        }

        const wizardRoot = document.querySelector<HTMLElement>(this.wz_class);
        if (!wizardRoot) {
            throw new Error(this.i18n.empty_wz);
        }

        this.root = wizardRoot;
        return wizardRoot;
    }

    getContentElement(wizardRoot: ParentNode): HTMLElement {
        const wizardContent = wizardRoot.querySelector<HTMLElement>(this.wz_content);
        if (!wizardContent) {
            throw new Error(this.i18n.empty_content);
        }

        return wizardContent;
    }

    getTotalSteps(): number {
        const wizardContent = this.getContentElement(this.getRoot());
        return wizardContent.querySelectorAll(this.wz_step).length;
    }

    getStepElement(index: number, wizardRoot: ParentNode = this.getRoot()): HTMLElement | null {
        const wizardContent = this.getContentElement(wizardRoot);
        const steps = Array.from(wizardContent.querySelectorAll<HTMLElement>(this.wz_step));
        return steps[index] ?? null;
    }

    isAsyncStep(index: number, wizardRoot: ParentNode = this.getRoot()): boolean {
        const stepElement = this.getStepElement(index, wizardRoot);
        if (!stepElement) {
            return false;
        }

        const asyncMarkers = [
            stepElement.getAttribute("data-wz-async"),
            stepElement.getAttribute("data-async-step")
        ];

        return asyncMarkers.some((value) => value === "" || value === "true");
    }

    createBeforeStepChangeContext(nextStep: number, trigger: WizardTrigger, wizardRoot: HTMLElement): BeforeStepChangeContext {
        const currentStep = this.getCurrentStep();

        return {
            wizard: this,
            currentStep,
            nextStep,
            trigger,
            currentStepElement: this.getStepElement(currentStep, wizardRoot),
            nextStepElement: this.getStepElement(nextStep, wizardRoot),
            isAsyncStep: this.isAsyncStep(currentStep, wizardRoot)
        };
    }

    setPendingState(isPending: boolean, wizardRoot: HTMLElement): void {
        this.pending = isPending;
        wizardRoot.setAttribute("data-wz-pending", String(isPending));
    }

    dispatchStepEvent(trigger: WizardTrigger, wizardRoot: HTMLElement): void {
        const eventNameMap: Record<WizardTrigger, string> = {
            next: "wz.btn.next",
            prev: "wz.btn.prev",
            "nav.forward": "wz.nav.forward",
            "nav.backward": "wz.nav.backward"
        };

        wizardRoot.dispatchEvent(new Event(eventNameMap[trigger], {
            bubbles: this.bubbles
        }));
    }

    async runBeforeStepChange(nextStep: number, trigger: WizardTrigger, wizardRoot: HTMLElement): Promise<boolean> {
        if (!this.before_step_change) {
            return true;
        }

        const context = this.createBeforeStepChangeContext(nextStep, trigger, wizardRoot);
        const detail: WizardPendingDetail = {
            target: this.wz_class,
            elem: wizardRoot,
            currentStep: context.currentStep,
            nextStep: context.nextStep,
            trigger: context.trigger,
            isAsyncStep: context.isAsyncStep
        };

        this.setPendingState(true, wizardRoot);
        wizardRoot.dispatchEvent(new CustomEvent<WizardPendingDetail>("wz.pending", {
            bubbles: this.bubbles,
            detail
        }));

        try {
            const result = await this.before_step_change(context);
            const allowed = result !== false;

            wizardRoot.dispatchEvent(new CustomEvent<WizardPendingDoneDetail>("wz.pending.done", {
                bubbles: this.bubbles,
                detail: {
                    ...detail,
                    allowed
                }
            }));

            return allowed;
        } catch (error) {
            wizardRoot.dispatchEvent(new CustomEvent<WizardPendingErrorDetail>("wz.pending.error", {
                bubbles: this.bubbles,
                detail: {
                    ...detail,
                    error
                }
            }));

            return false;
        } finally {
            this.setPendingState(false, wizardRoot);
        }
    }

    normalizeCurrentStep(): void {
        const totalSteps = this.steps || this.getTotalSteps();
        this.current_step = clampStep(this.current_step, totalSteps);
        this.last_step = clampStep(this.last_step, totalSteps);
    }

    syncUI(wizardRoot: HTMLElement): void {
        if (this.branch) {
            this.syncUIBranch(wizardRoot);
            return;
        }

        const wizardContent = this.getContentElement(wizardRoot);
        const contentSteps = Array.from(wizardContent.querySelectorAll<HTMLElement>(this.wz_step));

        this.normalizeCurrentStep();
        toggleActiveStep(contentSteps, this.getCurrentStep());

        if (this.nav) {
            const navigation = wizardRoot.querySelector<HTMLElement>(this.wz_nav);
            if (navigation) {
                const navigationSteps = Array.from(navigation.querySelectorAll<HTMLElement>(this.wz_step));
                toggleActiveStep(navigationSteps, this.getCurrentStep());
            }
        }

        if (this.buttons) {
            const buttons = wizardRoot.querySelector<HTMLElement>(this.wz_buttons);
            if (buttons) {
                const nextButton = buttons.querySelector<HTMLButtonElement>(`${this.wz_button}${this.wz_next}`);
                const prevButton = buttons.querySelector<HTMLButtonElement>(`${this.wz_button}${this.wz_prev}`);
                const finishButton = buttons.querySelector<HTMLButtonElement>(`${this.wz_button}${this.wz_finish}`);

                if (nextButton && prevButton && finishButton) {
                    this.checkButtons(nextButton, prevButton, finishButton);
                }
            }
        }
    }

    setupBranch(wizardRoot: HTMLElement): void {
        const scanned = this.scanBranch(wizardRoot);
        const lastValues = new Map<string, string>();
        scanned.fields.forEach((entry, fieldId) => {
            lastValues.set(fieldId, entry.defaultValue);
        });

        this.branch = {
            ...scanned,
            completed: new Map<string, BranchCompletionRecord>(),
            current: "",
            path: [],
            lastValues,
            fieldEventsBound: false
        };
        this.branch.path = this.computeCurrentBranchPath();
        this.branch.current = this.branch.path[0];
    }

    scanBranch(wizardRoot: HTMLElement): {
        graph: BranchGraph;
        stepElements: Map<string, HTMLElement>;
        fields: Map<string, BranchFieldEntry>;
        stepFields: Map<string, string[]>;
    } {
        const config = this.options.branching;
        if (!config) {
            throw new Error("branching configuration is missing.");
        }

        const wizardContent = this.getContentElement(wizardRoot);
        const contentSteps = Array.from(wizardContent.querySelectorAll<HTMLElement>(this.wz_step));
        if (contentSteps.length === 0) {
            throw new Error(this.i18n.empty_content);
        }

        const stepElements = new Map<string, HTMLElement>();
        contentSteps.forEach((stepEl) => {
            const id = stepEl.getAttribute("data-id");
            if (!id) {
                throw new Error("branching mode requires a unique data-id on every content step.");
            }

            if (stepElements.has(id)) {
                throw new Error(`duplicate content step data-id "${id}".`);
            }

            stepElements.set(id, stepEl);
        });

        const graph = buildBranchGraph(config, Array.from(stepElements.keys()));
        const { fields, stepFields } = scanBranchFields(stepElements);
        validateBranchFieldReferences(graph, fields, stepFields);

        return { graph, stepElements, fields, stepFields };
    }

    checkAndPrepareBranch(wizardRoot: HTMLElement): void {
        const branch = this.branch as BranchRuntime;
        const scanned = this.scanBranch(wizardRoot);

        const fields = new Map<string, BranchFieldEntry>();
        scanned.fields.forEach((entry, fieldId) => {
            const previous = branch.fields.get(fieldId);
            fields.set(fieldId, previous ? { ...entry, defaultValue: previous.defaultValue } : entry);
        });

        const lastValues = new Map<string, string>();
        fields.forEach((entry, fieldId) => {
            lastValues.set(fieldId, branch.lastValues.has(fieldId)
                ? branch.lastValues.get(fieldId) as string
                : entry.defaultValue);
        });

        branch.graph = scanned.graph;
        branch.stepElements = scanned.stepElements;
        branch.fields = fields;
        branch.stepFields = scanned.stepFields;
        branch.lastValues = lastValues;

        Array.from(branch.completed.keys()).forEach((stepId) => {
            if (!branch.graph.steps.has(stepId)) {
                branch.completed.delete(stepId);
            }
        });

        branch.path = this.computeCurrentBranchPath();
        if (!branch.path.includes(branch.current)) {
            branch.current = this.firstIncompleteBranchStep();
        }

        this.steps = scanned.stepElements.size;
        this.setNavBranch(wizardRoot);
        this.setButtons();
        this.syncUI(wizardRoot);
    }

    computeCurrentBranchPath(): string[] {
        const branch = this.branch as BranchRuntime;
        return computeBranchPath(branch.graph, (fieldId) => this.getBranchFieldValue(fieldId));
    }

    getBranchFieldValue(fieldId: string): string {
        const entry = this.branch?.fields.get(fieldId);
        if (!entry) {
            return "";
        }

        return typeof entry.el.value === "string" ? entry.el.value : String(entry.el.value ?? "");
    }

    firstIncompleteBranchStep(): string {
        const branch = this.branch as BranchRuntime;
        for (const stepId of branch.path) {
            if (!branch.completed.has(stepId)) {
                return stepId;
            }
        }

        return branch.path[branch.path.length - 1];
    }

    branchCompletedPrefix(): number {
        const branch = this.branch as BranchRuntime;
        let count = 0;
        for (const stepId of branch.path) {
            if (!branch.completed.has(stepId)) {
                break;
            }
            count += 1;
        }

        return count;
    }

    checkBranchStep(stepId: string, highlight: boolean): ValidationResult {
        const branch = this.branch as BranchRuntime;
        const fieldIds = branch.stepFields.get(stepId) ?? [];
        const fields = fieldIds
            .map((fieldId) => branch.fields.get(fieldId)?.el)
            .filter((field): field is WizardField => Boolean(field));

        if (fields.length === 0) {
            return { error: false, target: [] };
        }

        return validateFields(this.getContentElement(this.getRoot()), fields, {
            highlight: highlight && this.highlight,
            highlight_type: this.highlight_type,
            highlightElement: this.highlightElement.bind(this),
            resolveDependency: (dependencyId) => this.resolveBranchDependency(dependencyId)
        });
    }

    resolveBranchDependency(dependencyId: string): WizardField | null {
        const branch = this.branch as BranchRuntime;
        let entry = branch.fields.get(dependencyId);

        if (!entry) {
            branch.fields.forEach((candidate) => {
                if (!entry && candidate.el.getAttribute("id") === dependencyId) {
                    entry = candidate;
                }
            });
        }

        if (!entry || !branch.path.includes(entry.stepId)) {
            return null;
        }

        return entry.el;
    }

    recordBranchCompletion(stepId: string): void {
        const branch = this.branch as BranchRuntime;
        const step = branch.graph.steps.get(stepId);
        const index = branch.path.indexOf(stepId);
        if (!step || index === -1) {
            return;
        }

        const dependencies: Record<string, string> = {};
        step.dependsOn.forEach((fieldId) => {
            dependencies[fieldId] = this.getBranchFieldValue(fieldId);
        });

        branch.completed.set(stepId, {
            prefix: branch.path.slice(0, index + 1),
            dependencies
        });

        (branch.stepFields.get(stepId) ?? []).forEach((fieldId) => {
            branch.lastValues.set(fieldId, this.getBranchFieldValue(fieldId));
        });
    }

    async onClickBranch(element: HTMLElement): Promise<void> {
        const wizardRoot = this.getRoot();
        const branch = this.branch as BranchRuntime;
        if (this.pending) {
            return;
        }

        const currentIndex = branch.path.indexOf(branch.current);
        if (this.locked && this.locked_step === currentIndex) {
            wizardRoot.dispatchEvent(new Event("wz.lock", {
                bubbles: this.bubbles
            }));
            return;
        }

        const isButton = element.classList.contains(selectorToClassName(this.wz_button) ?? "");
        const isNavigationStep = !isButton && element.classList.contains(selectorToClassName(this.wz_step) ?? "");

        let targetIndex = currentIndex;
        let trigger: WizardTrigger | null = null;

        if (isButton) {
            if (element.classList.contains(selectorToClassName(this.wz_prev) ?? "")) {
                targetIndex = currentIndex - 1;
                trigger = "prev";
            } else if (element.classList.contains(selectorToClassName(this.wz_next) ?? "")) {
                targetIndex = currentIndex + 1;
                trigger = "next";
            }
        } else if (isNavigationStep) {
            const rawStep = element.getAttribute("data-wz-step");
            if (rawStep === null) {
                return;
            }

            targetIndex = Number.parseInt(rawStep, 10);
            if (!Number.isFinite(targetIndex)) {
                return;
            }

            if (targetIndex > currentIndex) {
                trigger = "nav.forward";
            } else if (targetIndex < currentIndex) {
                trigger = "nav.backward";
            }
        }

        if (!trigger || targetIndex === currentIndex) {
            return;
        }

        if (targetIndex < 0 || targetIndex >= branch.path.length) {
            return;
        }

        if (trigger === "nav.forward" || trigger === "nav.backward") {
            const navigableMax = Math.min(this.branchCompletedPrefix(), branch.path.length - 1);
            if (targetIndex > navigableMax) {
                return;
            }
        }

        if (targetIndex > currentIndex) {
            const checkForm = this.checkBranchStep(branch.current, true);
            if (checkForm.error) {
                wizardRoot.dispatchEvent(new CustomEvent<WizardErrorDetail>("wz.error", {
                    bubbles: this.bubbles,
                    detail: {
                        id: "form_validation",
                        msg: this.i18n.form_validation,
                        target: checkForm.target
                    }
                }));
                return;
            }

            this.recordBranchCompletion(branch.current);
        }

        this.dispatchStepEvent(trigger, wizardRoot);
        branch.current = branch.path[targetIndex];
        this.syncUI(wizardRoot);
    }

    onClickFinishBranch(): void {
        const wizardRoot = this.getRoot();
        const branch = this.branch as BranchRuntime;

        const currentCheck = this.checkBranchStep(branch.current, true);
        if (currentCheck.error) {
            wizardRoot.dispatchEvent(new CustomEvent<WizardErrorDetail>("wz.error", {
                bubbles: this.bubbles,
                detail: {
                    id: "form_validation",
                    msg: this.i18n.form_validation,
                    target: currentCheck.target
                }
            }));
            return;
        }
        this.recordBranchCompletion(branch.current);

        for (const stepId of branch.path) {
            const stepCheck = this.checkBranchStep(stepId, false);
            if (!branch.completed.has(stepId) || stepCheck.error) {
                branch.current = stepId;
                this.syncUI(wizardRoot);
                wizardRoot.dispatchEvent(new CustomEvent<WizardErrorDetail>("wz.error", {
                    bubbles: this.bubbles,
                    detail: {
                        id: "form_validation",
                        msg: this.i18n.form_validation,
                        target: stepCheck.target
                    }
                }));
                return;
            }
        }

        if (this.form) {
            wizardRoot.dispatchEvent(new CustomEvent<WizardBranchSubmitDetail>("wz.form.submit", {
                bubbles: this.bubbles,
                detail: {
                    values: this.branchValuesSnapshot()
                }
            }));
            return;
        }

        wizardRoot.dispatchEvent(new Event("wz.end", {
            bubbles: this.bubbles
        }));
    }

    onBranchFieldEvent(fieldId: string): void {
        const branch = this.branch;
        if (!branch) {
            return;
        }

        const entry = branch.fields.get(fieldId);
        if (!entry) {
            return;
        }

        const value = typeof entry.el.value === "string" ? entry.el.value : String(entry.el.value ?? "");
        if (branch.lastValues.get(fieldId) === value) {
            return;
        }
        branch.lastValues.set(fieldId, value);

        Array.from(branch.completed.keys()).forEach((stepId) => {
            const step = branch.graph.steps.get(stepId);
            if (step && step.dependsOn.includes(fieldId)) {
                branch.completed.delete(stepId);
            }
        });

        const oldPath = branch.path;
        const newPath = this.computeCurrentBranchPath();
        if (oldPath.length !== newPath.length || oldPath.some((stepId, index) => stepId !== newPath[index])) {
            let divergence = 0;
            while (
                divergence < oldPath.length
                && divergence < newPath.length
                && oldPath[divergence] === newPath[divergence]
            ) {
                divergence += 1;
            }

            const doomed = new Set([...oldPath.slice(divergence), ...newPath.slice(divergence)]);
            doomed.forEach((stepId) => {
                branch.completed.delete(stepId);
            });

            branch.path = newPath;
            if (!branch.path.includes(branch.current)) {
                branch.current = this.firstIncompleteBranchStep();
            }
        }

        this.syncUI(this.getRoot());
    }

    setBranchFieldEvents(): void {
        const wizardRoot = this.getRoot();
        const handler = (event: Event): void => {
            const target = event.target as HTMLElement | null;
            if (!target || typeof target.getAttribute !== "function") {
                return;
            }

            const fieldId = target.getAttribute("data-field-id");
            if (fieldId) {
                this.onBranchFieldEvent(fieldId);
            }
        };

        wizardRoot.addEventListener("input", handler);
        wizardRoot.addEventListener("change", handler);
        (this.branch as BranchRuntime).fieldEventsBound = true;
    }

    setNavBranch(wizardRoot: HTMLElement): void {
        let navigation = wizardRoot.querySelector<HTMLElement>(this.wz_nav);
        if (navigation && this.nav) {
            navigation.remove();
            navigation = null;
        }

        if (!navigation && this.nav) {
            const nav = document.createElement("aside");
            addClassNames(nav, [INTERNAL_CLASSES.nav]);
            addClassFromSelector(nav, this.wz_nav);
            nav.classList.add(this.wz_nav_style);
            wizardRoot.prepend(nav);
        }
    }

    createNavStepElement(title: string, index: number): HTMLElement {
        const navStep = document.createElement("div");
        addClassNames(navStep, [INTERNAL_CLASSES.step]);
        addClassFromSelector(navStep, this.wz_step);
        navStep.setAttribute("data-wz-step", String(index));
        navStep.style.setProperty("--wizard-step-index", String(index));

        if (this.navigation === "buttons") {
            navStep.classList.add("nav-buttons");
        }

        const dot = document.createElement("span");
        dot.classList.add("dot");
        navStep.appendChild(dot);

        const titleLabel = document.createElement("span");
        titleLabel.textContent = title;
        navStep.appendChild(titleLabel);

        return navStep;
    }

    syncUIBranch(wizardRoot: HTMLElement): void {
        const branch = this.branch as BranchRuntime;
        this.current_step = branch.path.indexOf(branch.current);

        branch.stepElements.forEach((stepEl, stepId) => {
            stepEl.classList.toggle("active", stepId === branch.current);
        });

        if (this.nav) {
            const navigation = wizardRoot.querySelector<HTMLElement>(this.wz_nav);
            if (navigation) {
                Array.from(navigation.children).forEach((child) => child.remove());
                branch.path.forEach((stepId, index) => {
                    const stepEl = branch.stepElements.get(stepId);
                    const title = stepEl?.getAttribute("data-wz-title") || `${this.i18n.title} ${index + 1}`;
                    const navStep = this.createNavStepElement(title, index);
                    navStep.classList.toggle("active", stepId === branch.current);
                    navStep.classList.toggle("done", branch.completed.has(stepId));
                    navigation.appendChild(navStep);
                });
            }
        }

        if (this.buttons) {
            const buttons = wizardRoot.querySelector<HTMLElement>(this.wz_buttons);
            if (buttons) {
                const nextButton = buttons.querySelector<HTMLButtonElement>(`${this.wz_button}${this.wz_next}`);
                const prevButton = buttons.querySelector<HTMLButtonElement>(`${this.wz_button}${this.wz_prev}`);
                const finishButton = buttons.querySelector<HTMLButtonElement>(`${this.wz_button}${this.wz_finish}`);

                if (nextButton && prevButton && finishButton) {
                    this.checkButtons(nextButton, prevButton, finishButton);
                }
            }
        }
    }

    branchStateSnapshot(): BranchState {
        const branch = this.branch as BranchRuntime;
        return {
            path: [...branch.path],
            current: branch.current,
            completed: branch.path.filter((stepId) => branch.completed.has(stepId))
        };
    }

    branchValuesSnapshot(): Record<string, string> {
        const branch = this.branch as BranchRuntime;
        const values: Record<string, string> = {};
        branch.path.forEach((stepId) => {
            (branch.stepFields.get(stepId) ?? []).forEach((fieldId) => {
                values[fieldId] = this.getBranchFieldValue(fieldId);
            });
        });

        return values;
    }

    branchDraftSnapshot(): BranchDraft {
        const branch = this.branch as BranchRuntime;
        const values: Record<string, string> = {};
        branch.fields.forEach((entry, fieldId) => {
            values[fieldId] = typeof entry.el.value === "string" ? entry.el.value : String(entry.el.value ?? "");
        });

        const completed: Record<string, BranchCompletionRecord> = {};
        branch.completed.forEach((record, stepId) => {
            completed[stepId] = {
                prefix: [...record.prefix],
                dependencies: { ...record.dependencies }
            };
        });

        return {
            version: 1,
            values,
            current: branch.current,
            completed
        };
    }

    restoreBranchDraft(snapshot: unknown): boolean {
        const branch = this.branch;
        if (!branch || !snapshot || typeof snapshot !== "object" || Array.isArray(snapshot)) {
            return false;
        }

        const draft = snapshot as Partial<BranchDraft> & {
            values?: Record<string, unknown>;
            completed?: Record<string, { prefix?: unknown; dependencies?: Record<string, unknown> }>;
        };

        if (draft.version !== 1) {
            return false;
        }

        if (!draft.values || typeof draft.values !== "object" || Array.isArray(draft.values)) {
            return false;
        }

        const fieldIds = Array.from(branch.fields.keys());
        const valueIds = Object.keys(draft.values);
        if (
            valueIds.length !== fieldIds.length
            || !fieldIds.every((fieldId) => Object.prototype.hasOwnProperty.call(draft.values, fieldId))
            || !Object.values(draft.values).every((value) => typeof value === "string")
        ) {
            return false;
        }

        if (typeof draft.current !== "string" || !branch.graph.steps.has(draft.current)) {
            return false;
        }

        if (!draft.completed || typeof draft.completed !== "object" || Array.isArray(draft.completed)) {
            return false;
        }

        for (const [stepId, record] of Object.entries(draft.completed)) {
            const step = branch.graph.steps.get(stepId);
            if (!step || !record || typeof record !== "object") {
                return false;
            }

            if (!Array.isArray(record.prefix) || !record.prefix.every((id) => typeof id === "string")) {
                return false;
            }

            const dependencies = record.dependencies;
            if (!dependencies || typeof dependencies !== "object" || Array.isArray(dependencies)) {
                return false;
            }

            const dependencyIds = Object.keys(dependencies);
            if (
                dependencyIds.length !== step.dependsOn.length
                || !step.dependsOn.every((dep) => dependencyIds.includes(dep))
                || !Object.values(dependencies).every((value) => typeof value === "string")
            ) {
                return false;
            }
        }

        const values = draft.values as Record<string, string>;
        branch.fields.forEach((entry, fieldId) => {
            entry.el.value = values[fieldId];
            branch.lastValues.set(fieldId, values[fieldId]);
        });

        branch.path = this.computeCurrentBranchPath();

        branch.completed.clear();
        for (const [stepId, record] of Object.entries(draft.completed)) {
            const index = branch.path.indexOf(stepId);
            if (index === -1) {
                continue;
            }

            const prefix = branch.path.slice(0, index + 1);
            const savedPrefix = record.prefix as string[];
            if (savedPrefix.length !== prefix.length || !savedPrefix.every((id, i) => id === prefix[i])) {
                continue;
            }

            const dependencies = record.dependencies as Record<string, string>;
            const dependenciesMatch = Object.entries(dependencies)
                .every(([fieldId, value]) => this.getBranchFieldValue(fieldId) === value);
            if (!dependenciesMatch) {
                continue;
            }

            if (this.checkBranchStep(stepId, false).error) {
                continue;
            }

            branch.completed.set(stepId, {
                prefix: [...savedPrefix],
                dependencies: { ...dependencies }
            });
        }

        const navigableMax = Math.min(this.branchCompletedPrefix(), branch.path.length - 1);
        const savedIndex = branch.path.indexOf(draft.current);
        branch.current = savedIndex === -1 || savedIndex > navigableMax
            ? this.firstIncompleteBranchStep()
            : draft.current;

        this.syncUI(this.getRoot());
        return true;
    }
}

export { DEFAULT_OPTIONS, Wizard };
export default Wizard;
