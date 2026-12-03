package rpc2

import (
	"context"
	"errors"
	"io"
	"log"
	"net"
	"reflect"
	"sync"
	"unicode"
	"unicode/utf8"

	"github.com/cenkalti/hub"
)

// Precompute the reflect type for error.  Can't use error directly
// because Typeof takes an empty interface value.  This is annoying.
var typeOfError = reflect.TypeOf((*error)(nil)).Elem()
var typeOfClient = reflect.TypeOf((*Client)(nil))
var typeOfContext = reflect.TypeOf((*context.Context)(nil)).Elem()

const (
	clientConnected hub.Kind = iota
	clientDisconnected
)

// Server responds to RPC requests made by Client.
type Server struct {
	handlers map[string]*handler
	eventHub *hub.Hub

	mutex     sync.Mutex // protects draining, conns and listeners
	draining  bool
	gate      *drainGate
	conns     map[*Client]struct{}
	listeners map[net.Listener]struct{}
}

type handler struct {
	fn        reflect.Value
	argType   reflect.Type
	replyType reflect.Type
	// wantsContext is set for handlers registered with HandleContext. Their
	// first argument is a context.Context instead of *Client.
	wantsContext bool
}

type connectionEvent struct {
	Client *Client
}

type disconnectionEvent struct {
	Client *Client
}

func (connectionEvent) Kind() hub.Kind    { return clientConnected }
func (disconnectionEvent) Kind() hub.Kind { return clientDisconnected }

// NewServer returns a new Server.
func NewServer() *Server {
	return &Server{
		handlers:  make(map[string]*handler),
		eventHub:  &hub.Hub{},
		gate:      newDrainGate(),
		conns:     make(map[*Client]struct{}),
		listeners: make(map[net.Listener]struct{}),
	}
}

// Handle registers the handler function for the given method. If a handler already exists for method, Handle panics.
func (s *Server) Handle(method string, handlerFunc interface{}) {
	addHandler(s.handlers, method, handlerFunc, false)
}

// HandleContext is like Handle but the handler's first argument is a
// context.Context carrying the scope of the request being handled. Pass that
// context to (*Client).CallContext on the *Client argument to explicitly
// associate reverse calls with this request; associated calls are allowed to
// complete after a graceful shutdown has begun. The handler function must
// have the shape:
//
//	func(ctx context.Context, client *Client, args *T, reply *R) error
func (s *Server) HandleContext(method string, handlerFunc interface{}) {
	addHandler(s.handlers, method, handlerFunc, true)
}

func addHandler(handlers map[string]*handler, mname string, handlerFunc interface{}, wantsContext bool) {
	if _, ok := handlers[mname]; ok {
		panic("rpc2: multiple registrations for " + mname)
	}

	method := reflect.ValueOf(handlerFunc)
	mtype := method.Type()
	// Method needs three ins: *client, *args, *reply.
	wantIns := 3
	if wantsContext {
		// ...or four: context.Context, *client, *args, *reply.
		wantIns = 4
	}
	if mtype.NumIn() != wantIns {
		log.Panicln("method", mname, "has wrong number of ins:", mtype.NumIn())
	}
	argIndex := 0
	if wantsContext {
		if mtype.In(0) != typeOfContext {
			log.Panicln("method", mname, "first argument", mtype.In(0).String(), "not context.Context")
		}
		argIndex = 1
	}
	// Client arg must be a pointer to rpc2.Client.
	clientType := mtype.In(argIndex)
	if clientType.Kind() != reflect.Ptr {
		log.Panicln("method", mname, "client type not a pointer:", clientType)
	}
	if clientType != typeOfClient {
		log.Panicln("method", mname, "first argument", clientType.String(), "not *rpc2.Client")
	}
	// Args arg need not be a pointer.
	argType := mtype.In(argIndex + 1)
	if !isExportedOrBuiltinType(argType) {
		log.Panicln(mname, "argument type not exported:", argType)
	}
	// Reply arg must be a pointer.
	replyType := mtype.In(argIndex + 2)
	if replyType.Kind() != reflect.Ptr {
		log.Panicln("method", mname, "reply type not a pointer:", replyType)
	}
	// Reply type must be exported.
	if !isExportedOrBuiltinType(replyType) {
		log.Panicln("method", mname, "reply type not exported:", replyType)
	}
	// Method needs one out.
	if mtype.NumOut() != 1 {
		log.Panicln("method", mname, "has wrong number of outs:", mtype.NumOut())
	}
	// The return type of the method must be error.
	if returnType := mtype.Out(0); returnType != typeOfError {
		log.Panicln("method", mname, "returns", returnType.String(), "not error")
	}
	handlers[mname] = &handler{
		fn:           method,
		argType:      argType,
		replyType:    replyType,
		wantsContext: wantsContext,
	}
}

// Is this type exported or a builtin?
func isExportedOrBuiltinType(t reflect.Type) bool {
	for t.Kind() == reflect.Ptr {
		t = t.Elem()
	}
	// PkgPath will be non-empty even for an exported type,
	// so we need to check the type name as well.
	return isExported(t.Name()) || t.PkgPath() == ""
}

// Is this an exported - upper case - name?
func isExported(name string) bool {
	rune, _ := utf8.DecodeRuneInString(name)
	return unicode.IsUpper(rune)
}

// OnConnect registers a function to run when a client connects.
func (s *Server) OnConnect(f func(*Client)) {
	s.eventHub.Subscribe(clientConnected, func(e hub.Event) {
		go f(e.(connectionEvent).Client)
	})
}

// OnDisconnect registers a function to run when a client disconnects.
func (s *Server) OnDisconnect(f func(*Client)) {
	s.eventHub.Subscribe(clientDisconnected, func(e hub.Event) {
		go f(e.(disconnectionEvent).Client)
	})
}

// Accept accepts connections on the listener and serves requests
// for each incoming connection.  Accept blocks; the caller typically
// invokes it in a go statement. Accept returns when the listener is closed,
// which Shutdown does for every listener passed to it.
func (s *Server) Accept(lis net.Listener) {
	s.mutex.Lock()
	if s.draining {
		s.mutex.Unlock()
		lis.Close()
		return
	}
	s.listeners[lis] = struct{}{}
	s.mutex.Unlock()

	for {
		conn, err := lis.Accept()
		if err != nil {
			if !errors.Is(err, net.ErrClosed) {
				log.Print("rpc.Serve: accept:", err.Error())
			}
			s.mutex.Lock()
			delete(s.listeners, lis)
			s.mutex.Unlock()
			return
		}
		go s.ServeConn(conn)
	}
}

// ServeConn runs the server on a single connection.
// ServeConn blocks, serving the connection until the client hangs up.
// The caller typically invokes ServeConn in a go statement.
// ServeConn uses the gob wire format (see package gob) on the
// connection.  To use an alternate codec, use ServeCodec.
func (s *Server) ServeConn(conn io.ReadWriteCloser) {
	s.ServeCodec(NewGobCodec(conn))
}

// ServeCodec is like ServeConn but uses the specified codec to
// decode requests and encode responses.
func (s *Server) ServeCodec(codec Codec) {
	s.ServeCodecWithState(codec, NewState())
}

// ServeCodecWithState is like ServeCodec but also gives the ability to
// associate a state variable with the client that persists across RPC calls.
func (s *Server) ServeCodecWithState(codec Codec, state *State) {
	s.mutex.Lock()
	if s.draining {
		s.mutex.Unlock()
		// The server has stopped accepting connections; do not start a new
		// session on this one.
		codec.Close()
		return
	}
	c := NewClientWithCodec(codec)
	c.server = true
	c.handlers = s.handlers
	c.State = state
	c.gate = s.gate
	s.conns[c] = struct{}{}
	s.mutex.Unlock()

	defer func() {
		s.mutex.Lock()
		delete(s.conns, c)
		s.mutex.Unlock()
		// Route through the client's close-once guard so a concurrent forced
		// shutdown cannot double-close the codec.
		c.closeCodec()
	}()

	s.eventHub.Publish(connectionEvent{c})
	c.Run()
	s.eventHub.Publish(disconnectionEvent{c})
}

// Shutdown begins a graceful shutdown. It stops accepting new connections,
// stops dispatching new top-level requests to each connection, and refuses
// reverse calls that are not explicitly associated with an in-flight
// request (see HandleContext and Client.CallContext). Requests that have
// already been received keep running, and associated reverse calls keep
// flowing in both directions until they complete.
//
// Shutdown waits for drain (the accepted requests and their associated
// reverse calls) to finish and then closes every connection, or stops early
// if ctx is done - for example when given a deadline. If ctx is done before
// drain completes, Shutdown forces the shutdown: pending calls, Done
// channels and DisconnectNotify are notified exactly once and the codecs are
// closed to unblock reads and writes. Shutdown returns ctx.Err() in that
// case and nil once drain completed naturally (even if the forced close hit
// only the final connection teardown).
//
// Shutdown is idempotent; concurrent and repeated calls observe the same
// drain. The bindings created before the shutdown started remain valid.
func (s *Server) Shutdown(ctx context.Context) error {
	s.mutex.Lock()
	if !s.draining {
		s.draining = true
		s.gate.beginDrain()
		for lis := range s.listeners {
			// Closing the listener unblocks Accept, which removes it.
			lis.Close()
		}
	}
	gate := s.gate
	s.mutex.Unlock()

	select {
	case <-gate.done:
		// Drain completed: byte-identical handling can stop now. Close the
		// connections so peers see a clean end and read loops terminate.
		s.closeConns()
		return nil
	case <-ctx.Done():
		// Prefer a drain that completed concurrently over reporting expiry.
		select {
		case <-gate.done:
			s.closeConns()
			return nil
		default:
		}
		gate.forceDrain()
		s.closeConns()
		return ctx.Err()
	}
}

// closeConns force-stops every tracked connection. Client.forceStop is
// idempotent, so repeated calls are safe.
func (s *Server) closeConns() {
	s.mutex.Lock()
	conns := make([]*Client, 0, len(s.conns))
	for c := range s.conns {
		conns = append(conns, c)
	}
	s.mutex.Unlock()
	for _, c := range conns {
		c.forceStop(ErrShutdown)
	}
}
