package rpc

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"reflect"
)

// callbackMarshal wraps the user-provided marshaller so CallbackRef values
// travel as their opaque wire identity and bind their group to the link on
// first successful send.
func callbackMarshal[R, T any](
	r Registry[R, T],
	linkID string,
	marshal func(v any) (T, error),
) func(v any) (T, error) {
	return func(v any) (T, error) {
		if base, ok := callbackBaseOf(v); ok {
			if err := prepareCallbackSend(r, linkID, base); err != nil {
				return *new(T), err
			}
		}

		return marshal(v)
	}
}

// callbackUnmarshal wraps the user-provided unmarshaller so wire payloads
// carrying the callback marker decode into typed CallbackRef values instead
// of failing like ordinary unknown structs.
func callbackUnmarshal[R, T any](
	r Registry[R, T],
	linkID string,
	unmarshal func(data T, v any) error,
) func(data T, v any) error {
	return func(data T, v any) error {
		targetType := reflect.TypeOf(v)
		if targetType.Kind() != reflect.Ptr {
			return unmarshal(data, v)
		}

		if refType, ok := isCallbackRefType(targetType.Elem()); ok {
			return decodeCallbackRef(r, linkID, data, refType, reflect.ValueOf(v).Elem(), unmarshal)
		}

		return unmarshal(data, v)
	}
}

func callbackBaseOf(v any) (*CallbackRefBase, bool) {
	rv := reflect.ValueOf(v)
	if rv.Kind() == reflect.Ptr {
		if rv.IsNil() {
			return nil, false
		}

		rv = rv.Elem()
	}

	if rv.Kind() != reflect.Struct {
		return nil, false
	}

	field := rv.FieldByName("CallbackRefBase")
	if !field.IsValid() || field.IsNil() {
		return nil, false
	}

	base, ok := field.Interface().(*CallbackRefBase)

	return base, ok
}

// prepareCallbackSend enforces link affinity at send time and registers the
// group with this registry so incoming invocations can reach its functions.
func prepareCallbackSend[R, T any](r Registry[R, T], linkID string, base *CallbackRefBase) error {
	group := base.group
	if group == nil {
		return fmt.Errorf("%w: reference is not bound to a local group", ErrCallbackTypeMismatch)
	}

	if err := group.bind(r.callbackRegistryID, linkID); err != nil {
		return err
	}

	r.rememberCallbackGroup(group)

	return nil
}

func decodeCallbackRef[R, T any](
	r Registry[R, T],
	linkID string,
	data T,
	refType reflect.Type,
	target reflect.Value,
	unmarshal func(data T, v any) error,
) error {
	// Round-trip through RawMessage so the marker struct can be inspected
	// independently of the transport's concrete T.
	raw, err := json.Marshal(data)
	if err != nil {
		return fmt.Errorf("%w: %v", ErrCallbackBadRequest, err)
	}

	var probe struct {
		Marker bool   `json:"__panrpc_cb__"`
		Group  string `json:"g"`
		Func   string `json:"f"`
		Type   string `json:"t"`
	}

	if err := json.Unmarshal(raw, &probe); err != nil {
		return fmt.Errorf("%w: %v", ErrCallbackBadRequest, err)
	}

	if !probe.Marker {
		return fmt.Errorf("%w: payload is not a callback reference", ErrCallbackTypeMismatch)
	}

	funcField, ok := refType.FieldByName("Func")
	if !ok {
		return fmt.Errorf("%w: CallbackRef has no Func field", ErrCallbackTypeMismatch)
	}

	funcType := funcField.Type
	if err := validateCallbackFuncType(funcType); err != nil {
		return err
	}

	// A mismatched type string is reported at decode time, never as a
	// reflection panic on the serving connection.
	if probe.Type != "" && probe.Type != funcType.String() {
		return fmt.Errorf("%w: peer registered %s, local signature is %s",
			ErrCallbackTypeMismatch, probe.Type, funcType.String())
	}

	base := &CallbackRefBase{
		ID:      probe.Func,
		groupID: probe.Group,
		typeStr: probe.Type,
		linkID:  linkID,
	}

	stub := makeCallbackStub(r, linkID, base, funcType, unmarshal)

	refValue := reflect.New(refType).Elem()
	refValue.FieldByName("CallbackRefBase").Set(reflect.ValueOf(base))
	refValue.FieldByName("Func").Set(stub)

	target.Set(refValue)

	return nil
}

// makeCallbackStub builds a value of the exact F type whose invocation is
// routed through the link the reference arrived on.
func makeCallbackStub[R, T any](
	r Registry[R, T],
	linkID string,
	base *CallbackRefBase,
	funcType reflect.Type,
	unmarshal func(data T, v any) error,
) reflect.Value {
	return reflect.MakeFunc(funcType, func(args []reflect.Value) (results []reflect.Value) {
		var callCtx context.Context

		payload := make([]interface{}, 0, len(args))

		for i, arg := range args {
			if i == 0 {
				v, ok := arg.Interface().(context.Context)
				if !ok {
					return errorResults(funcType, ErrInvalidArgs)
				}

				callCtx = v

				continue
			}

			payload = append(payload, arg.Interface())
		}

		value, err := r.callCallback(callCtx, linkID, base, payload, funcType, unmarshal)

		return assembleCallbackResults(funcType, value, err)
	})
}

func errorResults(funcType reflect.Type, err error) []reflect.Value {
	errValue := reflect.ValueOf(err)

	if funcType.NumOut() == 1 {
		return []reflect.Value{errValue}
	}

	return []reflect.Value{reflect.Zero(funcType.Out(0)), errValue}
}

func assembleCallbackResults(funcType reflect.Type, value any, err error) []reflect.Value {
	errValue := reflect.New(errorType).Elem()
	if err != nil {
		errValue.Set(reflect.ValueOf(err))
	}

	if funcType.NumOut() == 1 {
		return []reflect.Value{errValue}
	}

	valueValue := reflect.New(funcType.Out(0)).Elem()
	if err == nil && value != nil {
		converted, convErr := convertValue(reflect.ValueOf(value), funcType.Out(0))
		if convErr != nil {
			return []reflect.Value{valueValue, reflect.ValueOf(convErr)}
		}

		valueValue.Set(converted)
	}

	return []reflect.Value{valueValue, errValue}
}

// callCallback routes one stub invocation. It fails fast with recognizable
// sentinel errors when the link is gone or the group is closed instead of
// letting the request reach a connection that no longer owns the reference.
func (r Registry[R, T]) callCallback(
	ctx context.Context,
	linkID string,
	base *CallbackRefBase,
	args []interface{},
	funcType reflect.Type,
	unmarshal func(data T, v any) error,
) (any, error) {
	if base.linkID != linkID {
		return nil, ErrCallbackLinkMismatch
	}

	r.callbackGroupsLock.Lock()
	_, linkKnown := r.callbackLinks[linkID]
	session := r.callbackSessions[linkID]
	r.callbackGroupsLock.Unlock()

	if !linkKnown || session == nil {
		return nil, fmt.Errorf("%w: link is gone", ErrCallbackGroupClosed)
	}

	if group := r.lookupCallbackGroup(base.groupID); group != nil {
		// Owner-side invocation: a reference decoded by this same process can
		// only be called locally, never looped back over the wire.
		return group.invoke(base.ID, append([]interface{}{ctx}, args...)...)
	}

	waiter, err := session.send(ctx, callbackInvocation{
		Group: base.groupID,
		Func:  base.ID,
		Args:  args,
	})
	if err != nil {
		if errors.Is(err, ErrCallbackGroupClosed) {
			return nil, fmt.Errorf("%w: %v", ErrCallbackGroupClosed, err)
		}

		return nil, err
	}

	response, err := waiter()
	if err != nil {
		return nil, err
	}

	if sentinel := resolveSentinel(response.Sentinel); sentinel != nil {
		if response.Err == "" {
			return nil, sentinel
		}

		return nil, fmt.Errorf("%w: %s", sentinel, response.Err)
	}

	if response.Err != "" {
		return nil, errors.New(response.Err)
	}

	if funcType.NumOut() == 1 || len(response.Value) == 0 {
		return nil, nil
	}

	var wire T
	if err := json.Unmarshal(response.Value, &wire); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrCallbackBadRequest, err)
	}

	target := reflect.New(funcType.Out(0))
	if err := unmarshal(wire, target.Interface()); err != nil {
		return nil, err
	}

	return target.Elem().Interface(), nil
}
