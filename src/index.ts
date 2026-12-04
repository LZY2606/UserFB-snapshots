import "./styles/index.scss";
import Wizard from "./core/wizard";

export type {
    BeforeStepChangeContext,
    BeforeStepChangeHook,
    BeforeStepChangeResult,
    BranchCompletionReceipt,
    BranchDraftSnapshot,
    BranchEdge,
    BranchEdgeWhen,
    BranchingConfig,
    BranchState,
    BranchStepConfig,
    HighlightTypeMap,
    ResolvedWizardOptions,
    ValidationResult,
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
