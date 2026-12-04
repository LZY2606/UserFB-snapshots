package credstore

// APIError is the only error shape surfaced to clients. Messages are generic
// on purpose: an error must never disclose resource identifiers or other
// resource details; at most it reveals whether the presented credential exists.
type APIError struct {
	Code    string `json:"code"`
	Message string `json:"message"`
}

func (e *APIError) Error() string { return e.Code + ": " + e.Message }

const (
	CodeInvalidCredential    = "invalid_credential"
	CodeNotAuthorized        = "not_authorized"
	CodeCredentialRevoked    = "credential_revoked"
	CodeCredentialExhausted  = "credential_exhausted"
	CodeReservationConflict  = "reservation_conflict"
	CodeReservationLost      = "reservation_lost"
	CodeReservationExpired   = "reservation_expired"
	CodeUnknownRequest       = "unknown_request"
	CodeBadRequest           = "bad_request"
	CodeGateTimeout          = "gate_timeout"
	CodeClockNotControllable = "clock_not_controllable"
)

func apiErr(code, message string) *APIError {
	return &APIError{Code: code, Message: message}
}

// HTTPStatus maps an error code onto an HTTP status. Clients should branch on
// the stable code, not on the numeric status or the human readable message.
func HTTPStatus(code string) int {
	switch code {
	case CodeInvalidCredential:
		return 401
	case CodeNotAuthorized:
		return 403
	case CodeBadRequest:
		return 400
	case CodeReservationConflict, CodeReservationLost:
		return 409
	case CodeCredentialRevoked, CodeCredentialExhausted:
		return 410
	case CodeReservationExpired, CodeGateTimeout:
		return 408
	case CodeUnknownRequest:
		return 404
	case CodeClockNotControllable:
		return 405
	default:
		return 500
	}
}
