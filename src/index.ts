import "./styles/index.scss";
import Wizard from "./core/wizard";

export type {
    BeforeStepChangeContext,
    BeforeStepChangeHook,
    BeforeStepChangeResult,
    BranchCompletionRecord,
    BranchDraft,
    BranchEdge,
    BranchState,
    BranchStep,
    BranchWhen,
    BranchingOptions,
    HighlightTypeMap,
    ResolvedWizardOptions,
    ValidationResult,
    WizardBranchSubmitDetail,
    WizardErrorDetail,
    WizardField,
    WizardI18n,
    WizardPendingDetail,
    WizardPendingDoneDetail,
    WizardPendingErrorDetail,
    WizardNavigation,
    WizardOptions,
    WizardReadyDetail,
    WizardTrigger,
    WizardUpdateDetail
} from "./core/types";
export default Wizard;
