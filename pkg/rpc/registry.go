package rpc

import (
	"context"
	"errors"
	"reflect"
	"strings"
	"sync"

	"github.com/google/uuid"
	"github.com/pojntfx/panrpc/go/pkg/utils"
)

var (
	errorType   = reflect.TypeOf((*error)(nil)).Elem()
	contextType = reflect.TypeOf((*context.Context)(nil)).Elem()

	ErrInvalidFunctionCallPath = errors.New("invalid or empty function call path")
	ErrInvalidReturn           = errors.New("invalid return, can only return an error or a value and an error")
	ErrReturnValueTooComplex   = errors.New("invalid return, either the type doesn't match or is too complex and can't be inspected")
	ErrInvalidArgs             = errors.New("invalid arguments, first argument needs to be a context.Context")

	ErrCannotCallNonFunction = errors.New("can not call non function")
)

type key int

const (
	RemoteIDContextKey key = iota
	LinkIDContextKey

	DefaultResponseBufferLen = 1024
)

// recoverableCallError marks an error that should be reported to the caller as
// an error response instead of tearing down the whole link.
type recoverableCallError struct {
	err error
}

func (e *recoverableCallError) Error() string {
	return e.err.Error()
}

func (e *recoverableCallError) Unwrap() error {
	return e.err
}

func recoverable(err error) error {
	if err == nil {
		return nil
	}

	return &recoverableCallError{err: err}
}

type Message[T any] struct {
	Request  *T `json:"request"`
	Response *T `json:"response"`
}

type callResponse[T any] struct {
	value     T
	err       error
	cancelled bool
}

type wrappedChild struct {
	wrappee any
	wrapper *closureManager
}

func GetRemoteID(ctx context.Context) string {
	return ctx.Value(RemoteIDContextKey).(string)
}

type RegistryHooks struct {
	OnClientConnect    func(remoteID string)
	OnClientDisconnect func(remoteID string)
}

type LinkHooks RegistryHooks

// Registry exposes local RPCs and implements remote RPCs
type Registry[R, T any] struct {
	local  wrappedChild
	remote R

	remotes     map[string]R
	remotesLock *sync.Mutex

	hooks *RegistryHooks
}

// NewRegistry creates a new registry
func NewRegistry[R, T any]( // Type of remote RPCs to implement, type of nested values
	local any, // Struct of local RPCs to expose

	hooks *RegistryHooks, // Global hooks
) *Registry[R, T] {
	if hooks == nil {
		hooks = &RegistryHooks{}
	}

	return &Registry[R, T]{wrappedChild{
		local,
		&closureManager{
			closuresLock: sync.Mutex{},
			closures:     map[string]*closureEntry{},
			groups:       map[*CallbackGroup]string{},
			closedLinks:  map[string]bool{},
		},
	}, *new(R), map[string]R{}, &sync.Mutex{}, hooks}
}

func (r Registry[R, T]) makeRPC(
	// This is separate from the context that is the first argument to each RPC because we also
	// want to be able to cancel all in-flight RPCs if the context passed to a `Link*()` function is cancelled
	linkCtx context.Context,

	linkID string,

	name string,
	functionType reflect.Type,
	setErr func(err error),
	responseResolver *utils.Broadcaster[callResponse[T]],

	writeRequest func(b T) error,

	marshal func(v any) (T, error),
	unmarshal func(data T, v any) error,
) reflect.Value {
	return reflect.MakeFunc(functionType, func(args []reflect.Value) (results []reflect.Value) {
		defer func() {
			var err error
			if e := recover(); e != nil {
				var ok bool
				err, ok = e.(error)
				if !ok {
					err = utils.ErrPanickedWithNonErrorValue
				}

				// A recoverable error such as a closed callback group is
				// returned to the caller instead of tearing down the link.
				if _, ok := err.(*recoverableCallError); ok {
					results = errorResults(functionType, err)

					return
				}

				setErr(err)
			}

			// If we tried to return with an invalid results count, set them so that the call doesn't panic
			if len(results) != functionType.NumOut() {
				results = errorResults(functionType, err)
			}
		}()

		callID := uuid.NewString()

		cmd := utils.Request[T]{
			Call:     callID,
			Function: name,
			Args:     []T{},
		}

		var (
			ctx            context.Context
			callbackSends  []func(bool)
			callbackSendOK bool
		)
		defer func() {
			for _, finalize := range callbackSends {
				finalize(callbackSendOK)
			}
		}()

		for i, arg := range args {
			if i == 0 {
				v, ok := arg.Interface().(context.Context)
				if !ok {
					panic(ErrInvalidArgs)
				}
				ctx = v

				// Don't sent the context over the wire
				continue
			}

			if isCallbackRefType(arg.Type()) {
				meta, ok := callbackMetaFromValue(arg)
				if !ok || meta.group == nil {
					panic(recoverable(ErrCallbackNotRegistered))
				}

				entry, exists := meta.group.entry(meta.id)
				if !exists {
					panic(recoverable(ErrCallbackNotRegistered))
				}

				if err := registerGroupEntry(r.local.wrapper, meta.group, entry); err != nil {
					panic(recoverable(err))
				}

				finalize, err := meta.group.beginSend(r.local.wrapper, linkID)
				if err != nil {
					panic(recoverable(err))
				}
				callbackSends = append(callbackSends, finalize)

				b, err := marshal(callbackRefWire{Group: meta.groupID, Function: meta.id})
				if err != nil {
					panic(err)
				}
				cmd.Args = append(cmd.Args, b)

				continue
			}

			if arg.Kind() == reflect.Func {
				closureID, freeClosure, err := registerClosure(r.local.wrapper, arg.Interface())
				if err != nil {
					panic(err)
				}
				defer freeClosure()

				b, err := marshal(closureID)
				if err != nil {
					panic(err)
				}
				cmd.Args = append(cmd.Args, b)
			} else {
				b, err := marshal(arg.Interface())
				if err != nil {
					panic(err)
				}
				cmd.Args = append(cmd.Args, b)
			}
		}

		b, err := cmd.Marshal(marshal)
		if err != nil {
			panic(err)
		}

		rr, err := responseResolver.Receive(callID, ctx)
		if err != nil {
			panic(recoverable(err))
		}

		res := make(chan callResponse[T])
		go func() {
			defer responseResolver.Free(callID, context.Canceled)

			r, err := rr()
			if err != nil {
				r = &callResponse[T]{*new(T), err, true}
			}

			res <- *r
		}()

		if err := writeRequest(b); err != nil {
			panic(err)
		}

		// The request made it across, so the callback groups may consider
		// themselves bound to this link. Bind before waiting for the response
		// so that the receiver can already call the callback while this RPC
		// is still in flight.
		callbackSendOK = true
		for _, finalize := range callbackSends {
			finalize(true)
		}
		callbackSends = nil

		returnValues := []reflect.Value{}
		select {
		case rawReturnValue := <-res:
			if functionType.NumOut() == 1 {
				returnValue := reflect.New(functionType.Out(0))

				if rawReturnValue.err != nil {
					returnValue.Elem().Set(reflect.ValueOf(rawReturnValue.err))
				} else if !functionType.Out(0).Implements(errorType) {
					if err := unmarshal(rawReturnValue.value, returnValue.Interface()); err != nil {
						panic(err)
					}
				}

				returnValues = append(returnValues, returnValue.Elem())
			} else if functionType.NumOut() == 2 {
				valueReturnValue := reflect.New(functionType.Out(0))
				errReturnValue := reflect.New(functionType.Out(1))

				if !rawReturnValue.cancelled {
					if err := unmarshal(rawReturnValue.value, valueReturnValue.Interface()); err != nil {
						panic(err)
					}
				}

				if rawReturnValue.err != nil {
					errReturnValue.Elem().Set(reflect.ValueOf(rawReturnValue.err))
				}

				returnValues = append(returnValues, valueReturnValue.Elem(), errReturnValue.Elem())
			}
		case <-linkCtx.Done():
			panic(linkCtx.Err())
		}

		return returnValues
	})
}

func writeErrorResponse[T any](
	writeResponse func(b T) error,
	marshal func(v any) (T, error),
	callID string,
	err error,
) error {
	v, marshalErr := marshal(nil)
	if marshalErr != nil {
		return marshalErr
	}

	res := &utils.Response[T]{
		Call:  callID,
		Value: v,
		Err:   err.Error(),
	}

	b, marshalErr := res.Marshal(marshal)
	if marshalErr != nil {
		return marshalErr
	}

	return writeResponse(b)
}

func errorResults(functionType reflect.Type, err error) []reflect.Value {
	if err == nil {
		err = utils.ErrPanickedWithNonErrorValue
	}

	errReturnValue := reflect.ValueOf(err)
	if !errReturnValue.Type().AssignableTo(errorType) {
		errReturnValue = reflect.ValueOf(utils.ErrPanickedWithNonErrorValue)
	}

	if functionType.NumOut() == 1 {
		return []reflect.Value{errReturnValue}
	}

	if functionType.NumOut() == 2 {
		valueReturnValue := reflect.Zero(functionType.Out(0))

		return []reflect.Value{valueReturnValue, errReturnValue}
	}

	return nil
}

func (r Registry[R, T]) implementRemoteStructRecursively(
	ctx context.Context,

	linkID string,

	namePrefix string,

	remote reflect.Value,

	setErr func(err error),
	responseResolver *utils.Broadcaster[callResponse[T]],

	writeRequest func(b T) error,

	marshal func(v any) (T, error),
	unmarshal func(data T, v any) error,
) error {
	for i := 0; i < remote.NumField(); i++ {
		functionField := remote.Type().Field(i)
		functionType := functionField.Type

		prefix := ""
		if namePrefix != "" {
			prefix = "."
		}

		if functionType.Kind() == reflect.Struct {
			if err := r.implementRemoteStructRecursively(
				ctx,

				linkID,

				namePrefix+prefix+functionField.Name,

				remote.FieldByName(functionField.Name),

				setErr,
				responseResolver,

				writeRequest,

				marshal,
				unmarshal,
			); err != nil {
				return err
			}

			continue
		}

		if functionType.Kind() != reflect.Func {
			continue
		}

		if functionType.NumOut() <= 0 || functionType.NumOut() > 2 {
			return ErrInvalidReturn
		}

		if !functionType.Out(functionType.NumOut() - 1).Implements(errorType) {
			return ErrInvalidReturn
		}

		if functionType.NumIn() < 1 {
			return ErrInvalidArgs
		}

		if !functionType.In(0).Implements(contextType) {
			return ErrInvalidArgs
		}

		remote.
			FieldByName(functionField.Name).
			Set(r.makeRPC(
				ctx,

				linkID,

				namePrefix+prefix+functionField.Name,
				functionType,
				setErr,
				responseResolver,

				writeRequest,

				marshal,
				unmarshal,
			))
	}

	return nil
}

func (r Registry[R, T]) findLocalFunctionToCallRecursively(
	ctx context.Context,

	linkID string,

	req utils.Request[T],

	setErr func(err error),
	responseResolver *utils.Broadcaster[callResponse[T]],

	writeRequest func(b T) error,

	marshal func(v any) (T, error),
	unmarshal func(data T, v any) error,

	remoteID string,
) (
	function reflect.Value,
	args []reflect.Value,

	err error,
) {
	function, err = findMethodByFunctionCallPathRecursively(r.local.wrappee, req.Function)
	if err != nil {
		function, err = reflect.
			ValueOf(r.local.wrapper).
			MethodByName(req.Function), nil

		if function.Kind() != reflect.Func {
			return function, args, errors.Join(ErrCannotCallNonFunction, err)
		}
	}

	if function.Type().NumIn() != len(req.Args)+1 {
		return function, args, ErrInvalidArgsCount
	}

	for i := 0; i < function.Type().NumIn(); i++ {
		if i == 0 {
			// Add the context to the function arguments
			args = append(args, reflect.ValueOf(context.WithValue(context.WithValue(ctx, RemoteIDContextKey, remoteID), LinkIDContextKey, linkID)))

			continue
		}

		functionType := function.Type().In(i)
		argIndex := i - 1 // Capture the argument index

		if isCallbackRefType(functionType) {
			arg := reflect.New(functionType).Elem()

			var wire callbackRefWire
			if err := unmarshal(req.Args[argIndex], &wire); err != nil {
				return function, args, err
			}

			if wire.Group == "" || wire.Function == "" {
				return function, args, ErrCallbackNotRegistered
			}

			proxy := r.makeCallbackProxy(
				ctx,

				functionType,

				linkID,

				wire,

				setErr,
				responseResolver,

				writeRequest,

				marshal,
				unmarshal,
			)
			if !proxy.IsValid() {
				return function, args, ErrInvalidCallbackType
			}

			arg.FieldByName("Func").Set(proxy)
			arg.FieldByName("GroupID").SetString(wire.Group)
			arg.FieldByName("ID").SetString(wire.Function)

			args = append(args, arg)

			continue
		}

		if functionType.Kind() == reflect.Func {
			arg := reflect.MakeFunc(functionType, func(args []reflect.Value) (results []reflect.Value) {
				defer func() {
					var err error
					if e := recover(); e != nil {
						var ok bool
						err, ok = e.(error)
						if !ok {
							err = utils.ErrPanickedWithNonErrorValue
						}

						setErr(err)
					}

					// If we tried to return with an invalid results count, set them so that the call doesn't panic
					if len(results) != functionType.NumOut() {
						errReturnValue := reflect.ValueOf(err)

						if functionType.NumOut() == 1 {
							results = []reflect.Value{errReturnValue}
						} else if functionType.NumOut() == 2 {
							valueReturnValue := reflect.Zero(functionType.Out(0))

							results = []reflect.Value{valueReturnValue, errReturnValue}
						}
					}
				}()

				closureID := ""
				if err := unmarshal(req.Args[argIndex], &closureID); err != nil {
					panic(err)
				}

				rpc := r.makeRPC(
					ctx,

					linkID,

					"CallClosure",
					reflect.TypeOf(callClosureType(nil)),
					setErr,
					responseResolver,

					writeRequest,

					marshal,
					unmarshal,
				)

				var (
					ctx     context.Context
					rpcArgs = []interface{}{}
				)
				for i, arg := range args {
					if i == 0 {
						v, ok := arg.Interface().(context.Context)
						if !ok {
							panic(ErrInvalidArgs)
						}
						ctx = v

						// Don't sent the context over the wire
						continue
					}

					rpcArgs = append(rpcArgs, arg.Interface())
				}

				rcpRv, err := utils.Call(rpc, []reflect.Value{reflect.ValueOf(ctx), reflect.ValueOf(closureID), reflect.ValueOf(rpcArgs)})
				if err != nil {
					panic(err)
				}

				rv := []reflect.Value{}
				if functionType.NumOut() == 1 {
					returnValue := reflect.New(functionType.Out(0))

					returnValue.Elem().Set(rcpRv[1]) // Error return value is at index 1

					rv = append(rv, returnValue.Elem())
				} else if functionType.NumOut() == 2 {
					valueReturnValue := reflect.New(functionType.Out(0))
					errReturnValue := reflect.New(functionType.Out(1))

					if el := rcpRv[0].Elem(); el.IsValid() {
						convertedValueReturnType, err := convertValue(el, valueReturnValue.Type().Elem())
						if err != nil {
							panic(err)
						}

						valueReturnValue.Elem().Set(convertedValueReturnType)
					}
					errReturnValue.Elem().Set(rcpRv[1])

					rv = append(rv, valueReturnValue.Elem(), errReturnValue.Elem())
				}

				return rv
			})

			args = append(args, arg)
		} else {
			arg := reflect.New(functionType)

			if err := unmarshal(req.Args[argIndex], arg.Interface()); err != nil {
				return function, args, err
			}

			args = append(args, arg.Elem())
		}
	}

	return
}

// makeCallbackProxy builds the receiving side of a CallbackRef: a function
// value that, when called locally, performs a CallClosure RPC back to the
// providing side over the link it arrived on.
func (r Registry[R, T]) makeCallbackProxy(
	ctx context.Context,

	refType reflect.Type,

	linkID string,

	wire callbackRefWire,

	setErr func(err error),
	responseResolver *utils.Broadcaster[callResponse[T]],

	writeRequest func(b T) error,

	marshal func(v any) (T, error),
	unmarshal func(data T, v any) error,
) reflect.Value {
	field, ok := refType.FieldByName("Func")
	if !ok || field.Type.Kind() != reflect.Func {
		// CallbackRef always has a Func field; this guards future ref shapes.
		return reflect.Value{}
	}

	functionType := field.Type

	callClosure := r.makeRPC(
		ctx,

		linkID,

		"CallClosure",
		reflect.TypeOf(callClosureType(nil)),
		setErr,
		responseResolver,

		writeRequest,

		marshal,
		unmarshal,
	)

	return reflect.MakeFunc(functionType, func(args []reflect.Value) (results []reflect.Value) {
		var (
			callCtx context.Context = ctx
			rpcArgs                 = []interface{}{}
		)
		for i, arg := range args {
			if i == 0 {
				v, ok := arg.Interface().(context.Context)
				if !ok {
					panic(ErrInvalidArgs)
				}
				callCtx = v

				continue
			}

			rpcArgs = append(rpcArgs, arg.Interface())
		}

		rcpRv, err := utils.Call(callClosure, []reflect.Value{
			reflect.ValueOf(callCtx),
			reflect.ValueOf(wire.Function),
			reflect.ValueOf(rpcArgs),
		})
		if err != nil {
			panic(err)
		}

		rv := []reflect.Value{}
		if functionType.NumOut() == 1 {
			returnValue := reflect.New(functionType.Out(0))

			// The only return value is an error.
			if len(rcpRv) > 1 && !rcpRv[1].IsNil() {
				returnValue.Elem().Set(rcpRv[1])
			}

			rv = append(rv, returnValue.Elem())

			return rv
		}

		if functionType.NumOut() == 2 {
			valueReturnValue := reflect.New(functionType.Out(0))
			errReturnValue := reflect.New(functionType.Out(1))

			if el := rcpRv[0].Elem(); el.IsValid() {
				convertedValueReturnType, err := convertValue(el, valueReturnValue.Type().Elem())
				if err != nil {
					panic(err)
				}

				valueReturnValue.Elem().Set(convertedValueReturnType)
			}

			if !rcpRv[1].IsNil() {
				errReturnValue.Elem().Set(rcpRv[1])
			}

			rv = append(rv, valueReturnValue.Elem(), errReturnValue.Elem())
		}

		return rv
	})
}

func findMethodByFunctionCallPathRecursively(root interface{}, functionCallPath string) (reflect.Value, error) {
	functionCallPathParts := strings.Split(functionCallPath, ".")
	if len(functionCallPathParts) == 1 && functionCallPathParts[0] == "" { // `strings.Split` always returns at least one element
		return reflect.Value{}, ErrInvalidFunctionCallPath
	}

	// Traverse the path to get to the struct containing the function
	field := reflect.ValueOf(root)
	for _, name := range functionCallPathParts[:len(functionCallPathParts)-1] {
		if field.Kind() == reflect.Ptr {
			field = field.Elem()
		}

		if field.Kind() != reflect.Struct {
			return reflect.Value{}, ErrCannotCallNonFunction
		}

		field = field.FieldByName(name)
		if !field.IsValid() {
			return reflect.Value{}, ErrCannotCallNonFunction
		}
	}

	function := field.MethodByName(functionCallPathParts[len(functionCallPathParts)-1])
	if function.Kind() != reflect.Func {
		return reflect.Value{}, ErrCannotCallNonFunction
	}

	return function, nil
}

func convertValue(srcVal reflect.Value, dstType reflect.Type) (reflect.Value, error) {
	for srcVal.Kind() == reflect.Interface {
		srcVal = srcVal.Elem()
	}

	if srcVal.Type().ConvertibleTo(dstType) {
		return srcVal.Convert(dstType), nil
	}

	// We can't convert slices directly, we have to convert each element individually
	if srcVal.Kind() == reflect.Slice && dstType.Kind() == reflect.Slice {
		srcLen := srcVal.Len()
		dstSlice := reflect.MakeSlice(dstType, srcLen, srcLen)
		for i := 0; i < srcLen; i++ {
			elem, err := convertValue(srcVal.Index(i), dstType.Elem())
			if err != nil {
				return reflect.Value{}, err
			}

			dstSlice.Index(i).Set(elem)
		}

		return dstSlice, nil
	}

	return reflect.Value{}, ErrReturnValueTooComplex
}

// LinkMessage exposes local RPCs and implements remote RPCs via a message-based transport
func (r Registry[R, T]) LinkMessage(
	ctx context.Context, // Context for read, write and in-flight RPC operations

	writeRequest, // Function to write requests with
	writeResponse func(b T) error, // Function to write responses with

	readRequest, // Function to read requests with
	readResponse func() (T, error), // Function to read responses with

	marshal func(v any) (T, error), // Function to marshal nested values with
	unmarshal func(data T, v any) error, // Function to unmarshal nested values with

	hooks *LinkHooks, // Link hooks
) error {
	if hooks == nil {
		hooks = &LinkHooks{}
	}

	writeRequestCtx := func(b T) error {
		select {
		case <-ctx.Done():
			return ctx.Err()
		default:
		}

		return writeRequest(b)
	}

	writeResponseCtx := func(b T) error {
		select {
		case <-ctx.Done():
			return ctx.Err()
		default:
		}

		return writeResponse(b)
	}

	readRequestCtx := func() (T, error) {
		select {
		case <-ctx.Done():
			return *new(T), ctx.Err()
		default:
		}

		return readRequest()
	}

	readResponseCtx := func() (T, error) {
		select {
		case <-ctx.Done():
			return *new(T), ctx.Err()
		default:
		}

		return readResponse()
	}

	responseResolver := utils.NewBroadcaster[callResponse[T]]()

	// Every link gets its own identity so that callback groups can be
	// isolated per connection and bound irrevocably to the first link they
	// are sent over.
	linkID := uuid.NewString()

	remote := reflect.New(reflect.ValueOf(r.remote).Type()).Elem()

	var fatalErr error
	fatalErrLock := sync.NewCond(&sync.Mutex{})

	// Right now, we only report the first fatal error, fail fast and
	// don't wait for all goroutines to have exited. It is the job
	// of the caller to clean those up by making sure that the read/write
	// functions return errors - e.g. by closing the connection
	setErr := func(err error) {
		// Seal callback groups bound to this link before reporting the fatal
		// error, so that a client observing the disconnect can never reuse an
		// old reference on a reconnected link.
		r.local.wrapper.sealLink(linkID)

		if err == nil {
			responseResolver.Close(context.Canceled)
		} else {
			responseResolver.Close(err)
		}

		fatalErrLock.L.Lock()
		fatalErr = err
		fatalErrLock.Broadcast()
		fatalErrLock.L.Unlock()
	}

	// The user is responsible for cancelling the context after LinkMessage has returned,
	// so this is not a context leak
	go func() {
		<-ctx.Done()

		setErr(ctx.Err())
	}()

	go func() {
		if err := r.implementRemoteStructRecursively(
			ctx,

			linkID,

			"",

			remote,

			setErr,
			responseResolver,

			writeRequestCtx,

			marshal,
			unmarshal,
		); err != nil {
			setErr(err)
		}

		remoteID := uuid.NewString()

		r.remotesLock.Lock()
		r.remotes[remoteID] = remote.Interface().(R)

		if r.hooks.OnClientConnect != nil {
			r.hooks.OnClientConnect(remoteID)
		}

		r.remotesLock.Unlock()

		defer func() {
			r.remotesLock.Lock()
			delete(r.remotes, remoteID)

			if r.hooks.OnClientDisconnect != nil {
				r.hooks.OnClientDisconnect(remoteID)
			}

			r.remotesLock.Unlock()
		}()

		var wg sync.WaitGroup

		wg.Add(1)
		go func() {
			defer wg.Done()

			for {
				b, err := readRequestCtx()
				if err != nil {
					// setErr also seals every callback group bound to this
					// link, so old references cannot survive a reconnect.
					setErr(err)

					return
				}

				var req utils.Request[T]
				if err := req.Unmarshal(b, unmarshal); err != nil {
					setErr(err)

					return
				}

				go func() {
					function, args, err := r.findLocalFunctionToCallRecursively(
						ctx,

						linkID,

						req,

						setErr,
						responseResolver,

						writeRequestCtx,

						marshal,
						unmarshal,

						remoteID,
					)
					if err != nil {
						// A bad argument (for example a callback reference from
						// another link) is reported to the caller as an error
						// response; it must not tear down the connection.
						if writeErr := writeErrorResponse(writeRequestCtx, marshal, req.Call, err); writeErr != nil {
							setErr(writeErr)

							return
						}

						return
					}

					go func() {
						res, err := utils.Call(function, args)
						if err != nil {
							setErr(err)

							return
						}

						switch len(res) {
						case 0:
							v, err := marshal(nil)
							if err != nil {
								setErr(err)

								return
							}

							res := &utils.Response[T]{
								Call:  req.Call,
								Value: v,
								Err:   "",
							}

							b, err := res.Marshal(marshal)
							if err != nil {
								setErr(err)

								return
							}

							if err := writeResponseCtx(b); err != nil {
								setErr(err)

								return
							}
						case 1:
							if res[0].Type().Implements(errorType) && !res[0].IsNil() {
								v, err := marshal(nil)
								if err != nil {
									setErr(err)

									return
								}

								res := &utils.Response[T]{
									Call:  req.Call,
									Value: v,
									Err:   res[0].Interface().(error).Error(),
								}

								b, err := res.Marshal(marshal)
								if err != nil {
									setErr(err)

									return
								}

								if err := writeResponseCtx(b); err != nil {
									setErr(err)

									return
								}
							} else {
								v, err := marshal(res[0].Interface())
								if err != nil {
									setErr(err)

									return
								}

								res := &utils.Response[T]{
									Call:  req.Call,
									Value: v,
									Err:   "",
								}

								b, err := res.Marshal(marshal)
								if err != nil {
									setErr(err)

									return
								}

								if err := writeResponseCtx(b); err != nil {
									setErr(err)

									return
								}
							}
						case 2:
							v, err := marshal(res[0].Interface())
							if err != nil {
								setErr(err)

								return
							}

							if res[1].Interface() == nil {
								res := &utils.Response[T]{
									Call:  req.Call,
									Value: v,
									Err:   "",
								}

								b, err := res.Marshal(marshal)
								if err != nil {
									setErr(err)

									return
								}

								if err := writeResponseCtx(b); err != nil {
									setErr(err)

									return
								}
							} else {
								res := &utils.Response[T]{
									Call:  req.Call,
									Value: v,
									Err:   res[1].Interface().(error).Error(),
								}

								b, err := marshal(res)
								if err != nil {
									setErr(err)

									return
								}

								if err := writeResponseCtx(b); err != nil {
									setErr(err)

									return
								}
							}
						}
					}()
				}()
			}
		}()

		wg.Add(1)
		go func() {
			defer wg.Done()

			for {
				b, err := readResponseCtx()
				if err != nil {
					setErr(err)

					return
				}

				var res utils.Response[T]
				if err := res.Unmarshal(b, unmarshal); err != nil {
					setErr(err)

					return
				}

				err = decodeRemoteError(strings.TrimSpace(res.Err))

				go responseResolver.Publish(res.Call, callResponse[T]{res.Value, err, false})
			}
		}()

		wg.Wait()
	}()

	fatalErrLock.L.Lock()
	err := fatalErr
	if err == nil {
		fatalErrLock.Wait()

		err = fatalErr
	}
	fatalErrLock.L.Unlock()

	return err
}

// LinkStream exposes local RPCs and implements remote RPCs via a stream-based transport
func (r Registry[R, T]) LinkStream(
	ctx context.Context, // Context for read, write and in-flight RPC operations

	encode func(v Message[T]) error, // Function to encode messages with
	decode func(v *Message[T]) error, // Function to decode messages with

	marshal func(v any) (T, error), // Function to marshal nested values with
	unmarshal func(data T, v any) error, // Function to unmarshal nested values with

	hooks *LinkHooks, // Link hooks
) error {
	var (
		decodeDone = make(chan struct{})
		decodeErr  error

		requests  = make(chan T)
		responses = make(chan T)
	)
	go func() {
		for {
			var msg Message[T]
			if err := decode(&msg); err != nil {
				decodeErr = err

				close(decodeDone)

				break
			}

			if msg.Request != nil {
				requests <- *msg.Request
			}

			if msg.Response != nil {
				responses <- *msg.Response
			}
		}
	}()

	return r.LinkMessage(
		ctx,

		func(b T) error {
			return encode(Message[T]{
				Request: &b,
			})
		},
		func(b T) error {
			return encode(Message[T]{
				Response: &b,
			})
		},

		func() (T, error) {
			select {
			case <-decodeDone:
				return *new(T), decodeErr
			case request := <-requests:
				return request, nil
			}
		},
		func() (T, error) {
			select {
			case <-decodeDone:
				return *new(T), decodeErr
			case response := <-responses:
				return response, nil
			}
		},

		marshal,
		unmarshal,

		hooks,
	)
}

// ForRemotes iterates over the list of connected remotes
func (r Registry[R, T]) ForRemotes(
	cb func(remoteID string, remote R) error, // Function to execute for each remote
) error {
	r.remotesLock.Lock()
	defer r.remotesLock.Unlock()

	for remoteID, remote := range r.remotes {
		if err := cb(remoteID, remote); err != nil {
			return err
		}
	}

	return nil
}
