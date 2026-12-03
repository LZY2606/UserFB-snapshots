// Package rpc2 provides bi-directional RPC client and server similar to net/rpc.
package rpc2

import (
	"context"
	"errors"
	"io"
	"log"
	"reflect"
	"sync"
)

// Client represents an RPC Client.
// There may be multiple outstanding Calls associated
// with a single Client, and a Client may be used by
// multiple goroutines simultaneously.
type Client struct {
	mutex      sync.Mutex // protects pending, seq, request
	sending    sync.Mutex
	request    Request // temp area used in send()
	seq        uint64
	pending    map[uint64]*Call
	closing    bool
	shutdown   bool
	server     bool
	codec      Codec
	handlers   map[string]*handler
	disconnect chan struct{}
	State      *State // additional information to associate with client
	blocking   bool   // whether to block request handling

	// The fields below coordinate an in-progress server graceful shutdown.
	// gate is non-nil only for connections owned by a Server.
	gate          *drainGate
	disconnOne    sync.Once // ensures disconnect is closed exactly once
	forceOnce     sync.Once // ensures pending calls are completed once
	codecOnce     sync.Once // ensures the codec is closed once
	codecCloseErr error
}

// NewClient returns a new Client to handle requests to the
// set of services at the other end of the connection.
// It adds a buffer to the write side of the connection so
// the header and payload are sent as a unit.
func NewClient(conn io.ReadWriteCloser) *Client {
	return NewClientWithCodec(NewGobCodec(conn))
}

// NewClientWithCodec is like NewClient but uses the specified
// codec to encode requests and decode responses.
func NewClientWithCodec(codec Codec) *Client {
	return &Client{
		codec:      codec,
		pending:    make(map[uint64]*Call),
		handlers:   make(map[string]*handler),
		disconnect: make(chan struct{}),
		seq:        1, // 0 means notification.
	}
}

// SetBlocking puts the client in blocking mode.
// In blocking mode, received requests are processes synchronously.
// If you have methods that may take a long time, other subsequent requests may time out.
//
// Because the read loop runs the handler, a blocking handler cannot make a
// reverse call that waits for a response on the same connection: the response
// could only be read by the loop that is busy running the handler.
func (c *Client) SetBlocking(blocking bool) {
	c.mutex.Lock()
	c.blocking = blocking
	c.mutex.Unlock()
}

func (c *Client) isBlocking() bool {
	c.mutex.Lock()
	blocking := c.blocking
	c.mutex.Unlock()
	return blocking
}

// Run the client's read loop.
// You must run this method before calling any methods on the server.
func (c *Client) Run() {
	c.readLoop()
}

// DisconnectNotify returns a channel that is closed
// when the client connection has gone away.
func (c *Client) DisconnectNotify() chan struct{} {
	return c.disconnect
}

// HandleContext is like Handle but the handler's first argument is a
// context.Context, so a client-side handler can also associate any reverse
// calls it makes back into the server with the request being handled.
func (c *Client) HandleContext(method string, handlerFunc interface{}) {
	addHandler(c.handlers, method, handlerFunc, true)
}

// Handle registers the handler function for the given method. If a handler already exists for method, Handle panics.
func (c *Client) Handle(method string, handlerFunc interface{}) {
	addHandler(c.handlers, method, handlerFunc, false)
}

// readLoop reads messages from codec.
// It reads a reqeust or a response to the previous request.
// If the message is request, calls the handler function.
// If the message is response, sends the reply to the associated call.
func (c *Client) readLoop() {
	var err error
	var req Request
	var resp Response
	for err == nil {
		req = Request{}
		resp = Response{}
		if err = c.codec.ReadHeader(&req, &resp); err != nil {
			break
		}

		if req.Method != "" {
			// request comes to server
			if err = c.readRequest(&req); err != nil {
				debugln("rpc2: error reading request:", err.Error())
			}
		} else {
			// response comes to client
			if err = c.readResponse(&resp); err != nil {
				debugln("rpc2: error reading response:", err.Error())
			}
		}
	}
	// Terminate pending calls.
	c.mutex.Lock()
	closing := c.closing
	// A forced shutdown sets shutdown before closing the codec, so a read
	// error caused by that close should still report ErrShutdown rather than
	// whatever error the transport surfaced.
	shutdown := c.shutdown
	c.mutex.Unlock()
	if shutdown {
		err = ErrShutdown
	} else if err == io.EOF {
		if closing {
			err = ErrShutdown
		} else {
			err = io.ErrUnexpectedEOF
		}
	}
	c.completePending(err)
	if err != io.EOF && !closing && !c.server {
		debugln("rpc2: client protocol error:", err)
	}
	c.closeDisconnect()
	if !closing {
		c.closeCodec()
	}
}

// completePending sets err on every pending call and signals each Done
// channel. It runs at most once: whichever of the read loop and an explicit
// forced shutdown gets here first does the work, so callers see exactly one
// completion notification per call.
// completePending sets err on every pending call and signals each Done
// channel. It runs at most once: whichever of the read loop and an explicit
// forced shutdown gets here first does the work, so callers see exactly one
// completion notification per call.
//
// It deliberately takes only c.mutex and never c.sending. c.sending is held
// across a codec write, which can block indefinitely on a stuck transport;
// forceStop must be able to complete calls without waiting for that writer.
// The pending map itself is guarded by c.mutex, which send only holds for map
// updates, never across I/O.
func (c *Client) completePending(err error) {
	c.forceOnce.Do(func() {
		c.mutex.Lock()
		c.shutdown = true
		pending := c.pending
		c.pending = make(map[uint64]*Call)
		c.mutex.Unlock()

		for _, call := range pending {
			call.Error = err
			call.releaseReverse()
			call.done()
		}
	})
}

// closeDisconnect closes the DisconnectNotify channel at most once.
func (c *Client) closeDisconnect() {
	c.disconnOne.Do(func() { close(c.disconnect) })
}

// closeCodec closes the underlying codec at most once, so the teardown paths
// (Close, forceStop and the read loop) cannot double-close it.
func (c *Client) closeCodec() error {
	c.codecOnce.Do(func() { c.codecCloseErr = c.codec.Close() })
	return c.codecCloseErr
}

// forceStop aborts the connection immediately. It never waits on a codec
// read or write: pending calls and the disconnect channel are notified
// exactly once, and the codec is closed to unblock any goroutine stuck in
// transport I/O.
func (c *Client) forceStop(err error) {
	c.mutex.Lock()
	c.shutdown = true
	c.mutex.Unlock()

	c.completePending(err)
	c.closeCodec()
	c.closeDisconnect()
}

func (c *Client) handleRequest(req Request, method *handler, argv reflect.Value, scope *requestScope) {
	// Invoke the method, providing a new value for the reply.
	replyv := reflect.New(method.replyType.Elem())

	var returnValues []reflect.Value
	if method.wantsContext {
		ctx := context.Background()
		if scope != nil {
			ctx = scope.context()
		}
		returnValues = method.fn.Call([]reflect.Value{reflect.ValueOf(ctx), reflect.ValueOf(c), argv, replyv})
	} else {
		returnValues = method.fn.Call([]reflect.Value{reflect.ValueOf(c), argv, replyv})
	}

	// Do not send response if request is a notification.
	if req.Seq == 0 {
		if scope != nil {
			scope.finish()
		}
		return
	}

	// A top-level request may still be answered after draining starts; only a
	// forced shutdown stops response writes. The write is attempted before the
	// scope is finished so the peer sees the completion, and a failed write
	// (codec closed) cannot block drain indefinitely.
	errInter := returnValues[0].Interface()
	errmsg := ""
	if errInter != nil {
		errmsg = errInter.(error).Error()
	}
	resp := &Response{
		Seq:   req.Seq,
		Error: errmsg,
	}
	if c.gate == nil || !c.gate.isForced() {
		if err := c.codec.WriteResponse(resp, replyv.Interface()); err != nil {
			debugln("rpc2: error writing response:", err.Error())
		}
	}
	if scope != nil {
		scope.finish()
	}
}

func (c *Client) readRequest(req *Request) error {
	// Requests arriving at a server connection are top-level (peer-initiated)
	// requests. Once draining has begun they are rejected, but their body is
	// still consumed so that responses to in-flight reverse calls keep flowing
	// over the same connection. Requests arriving at a plain client are
	// reverse calls made by the server and are always handled.
	var scope *requestScope
	if c.server && c.gate != nil {
		if !c.gate.enterTopLevel() {
			if err := c.codec.ReadRequestBody(nil); err != nil {
				return err
			}
			if req.Seq == 0 {
				return nil
			}
			resp := &Response{
				Seq:   req.Seq,
				Error: ErrShutdown.Error(),
			}
			return c.codec.WriteResponse(resp, resp)
		}
		scope = &requestScope{conn: c, gate: c.gate}
	}

	method, ok := c.handlers[req.Method]
	if !ok {
		if err := c.codec.ReadRequestBody(nil); err != nil {
			if scope != nil {
				scope.finish()
			}
			return err
		}
		if req.Seq == 0 {
			if scope != nil {
				scope.finish()
			}
			return nil
		}
		resp := &Response{
			Seq:   req.Seq,
			Error: "rpc2: can't find method " + req.Method,
		}
		if scope != nil {
			defer scope.finish()
			return c.codec.WriteResponse(resp, resp)
		}
		return c.codec.WriteResponse(resp, resp)
	}

	// Decode the argument value.
	var argv reflect.Value
	argIsValue := false // if true, need to indirect before calling.
	if method.argType.Kind() == reflect.Ptr {
		argv = reflect.New(method.argType.Elem())
	} else {
		argv = reflect.New(method.argType)
		argIsValue = true
	}
	// argv guaranteed to be a pointer now.
	if err := c.codec.ReadRequestBody(argv.Interface()); err != nil {
		if scope != nil {
			scope.finish()
		}
		return err
	}
	if argIsValue {
		argv = argv.Elem()
	}

	if c.isBlocking() {
		c.handleRequest(*req, method, argv, scope)
	} else {
		go c.handleRequest(*req, method, argv, scope)
	}

	return nil
}

func (c *Client) readResponse(resp *Response) error {
	seq := resp.Seq
	c.mutex.Lock()
	call := c.pending[seq]
	delete(c.pending, seq)
	c.mutex.Unlock()

	var err error
	switch {
	case call == nil:
		// We've got no pending call. That usually means that
		// WriteRequest partially failed, and call was already
		// removed; response is a server telling us about an
		// error reading request body. We should still attempt
		// to read error body, but there's no one to give it to.
		err = c.codec.ReadResponseBody(nil)
		if err != nil {
			err = errors.New("reading error body: " + err.Error())
		}
	case resp.Error != "":
		// We've got an error response. Give this to the request;
		// any subsequent requests will get the ReadResponseBody
		// error if there is one.
		call.Error = ServerError(resp.Error)
		err = c.codec.ReadResponseBody(nil)
		if err != nil {
			err = errors.New("reading error body: " + err.Error())
		}
		call.releaseReverse()
		call.done()
	default:
		err = c.codec.ReadResponseBody(call.Reply)
		if err != nil {
			call.Error = errors.New("reading body " + err.Error())
		}
		call.releaseReverse()
		call.done()
	}

	return err
}

// Close waits for active calls to finish and closes the codec.
func (c *Client) Close() error {
	c.mutex.Lock()
	if c.shutdown || c.closing {
		c.mutex.Unlock()
		return ErrShutdown
	}
	c.closing = true
	c.mutex.Unlock()
	return c.closeCodec()
}

// Go invokes the function asynchronously.  It returns the Call structure representing
// the invocation.  The done channel will signal when the call is complete by returning
// the same Call object.  If done is nil, Go will allocate a new channel.
// If non-nil, done must be buffered or Go will deliberately crash.
func (c *Client) Go(method string, args interface{}, reply interface{}, done chan *Call) *Call {
	call := new(Call)
	call.Method = method
	call.Args = args
	call.Reply = reply
	if done == nil {
		done = make(chan *Call, 10) // buffered.
	} else {
		// If caller passes done != nil, it must arrange that
		// done has enough buffer for the number of simultaneous
		// RPCs that will be using that channel.  If the channel
		// is totally unbuffered, it's best not to run at all.
		if cap(done) == 0 {
			log.Panic("rpc2: done channel is unbuffered")
		}
	}
	call.Done = done
	// A call refused by send already carries ErrShutdown and has strobed Done.
	c.send(call, nil)
	return call
}

// CallContext is like Call but explicitly associates the call with the
// top-level request being handled. Pass the context.Context the handler
// received (see Server.HandleContext); the reverse call is then allowed to
// complete even after a graceful shutdown has begun, as long as that
// top-level request is still in flight on this connection.
//
// A context without an rpc2 request scope (for example
// context.Background()) is still accepted on a plain client, but on a
// server connection after draining has started such a call is refused with
// ErrShutdown: there is no way to tell which in-flight request it belongs to.
func (c *Client) CallContext(ctx context.Context, method string, args, reply interface{}) error {
	call, err := c.goWithScope(method, args, reply, make(chan *Call, 1), scopeFromContext(ctx))
	if err != nil {
		return err
	}
	select {
	case <-call.Done:
		return call.Error
	case <-ctx.Done():
		return ctx.Err()
	}
}

// CallWithContext invokes the named function, waits for it to complete, and
// returns its error status, or an error from Context timeout.
//
// The context only bounds how long the caller waits; it does not associate
// the call with a request (see CallContext). If the context is cancelled the
// call remains pending internally so that its eventual response is still
// consumed from the connection.
func (c *Client) CallWithContext(ctx context.Context, method string, args interface{}, reply interface{}) error {
	call := c.Go(method, args, reply, make(chan *Call, 1))
	select {
	case <-call.Done:
		return call.Error
	case <-ctx.Done():
		return ctx.Err()
	}
}

// Call invokes the named function, waits for it to complete, and returns its error status.
func (c *Client) Call(method string, args interface{}, reply interface{}) error {
	return c.CallWithContext(context.Background(), method, args, reply)
}

func (call *Call) done() {
	select {
	case call.Done <- call:
		// ok
	default:
		// We don't want to block here.  It is the caller's responsibility to make
		// sure the channel has enough buffer space. See comment in Go().
		debugln("rpc2: discarding Call reply due to insufficient Done chan capacity")
	}
}

// releaseReverse gives back the graceful-shutdown slot reserved for this
// reverse call, if any. It is safe to call more than once.
func (call *Call) releaseReverse() {
	if call.gate != nil {
		call.gate.leaveReverse()
		call.gate = nil
	}
}

// ServerError represents an error that has been returned from
// the remote side of the RPC connection.
type ServerError string

func (e ServerError) Error() string {
	return string(e)
}

// ErrShutdown is returned when the connection is closing or closed.
var ErrShutdown = errors.New("connection is shut down")

// Call represents an active RPC.
type Call struct {
	Method string      // The name of the service and method to call.
	Args   interface{} // The argument to the function (*struct).
	Reply  interface{} // The reply from the function (*struct).
	Error  error       // After completion, the error status.
	Done   chan *Call  // Strobes when call is complete.

	// gate tracks the graceful-shutdown slot reserved for this reverse call.
	// It is set for calls sent on a server connection.
	gate *drainGate
}

// goWithScope is Go with an optional explicit request scope that associates
// the call with an in-flight top-level request.
func (c *Client) goWithScope(method string, args, reply interface{}, done chan *Call, scope *requestScope) (*Call, error) {
	call := new(Call)
	call.Method = method
	call.Args = args
	call.Reply = reply
	if done == nil {
		done = make(chan *Call, 10) // buffered.
	} else if cap(done) == 0 {
		log.Panic("rpc2: done channel is unbuffered")
	}
	call.Done = done
	return call, c.send(call, scope)
}

// send registers and encodes a call. On a server connection it first reserves
// a graceful-shutdown slot, refusing calls that are not allowed to proceed.
func (c *Client) send(call *Call, scope *requestScope) error {
	c.sending.Lock()
	defer c.sending.Unlock()

	// Register this call.
	c.mutex.Lock()
	if c.shutdown || c.closing {
		c.mutex.Unlock()
		call.Error = ErrShutdown
		call.done()
		return ErrShutdown
	}
	if c.server && c.gate != nil && !c.gate.beginReverse(c, scope) {
		c.mutex.Unlock()
		call.Error = ErrShutdown
		call.done()
		return ErrShutdown
	}
	if c.gate != nil {
		call.gate = c.gate
	}
	seq := c.seq
	c.seq++
	c.pending[seq] = call
	c.mutex.Unlock()

	// Encode and send the request.
	c.request.Seq = seq
	c.request.Method = call.Method
	err := c.codec.WriteRequest(&c.request, call.Args)
	if err != nil {
		c.mutex.Lock()
		removed := c.pending[seq]
		delete(c.pending, seq)
		c.mutex.Unlock()
		if removed != nil {
			removed.Error = err
			removed.releaseReverse()
			removed.done()
		}
		return err
	}
	return nil
}

// Notify sends a request to the receiver but does not wait for a return value.
func (c *Client) Notify(method string, args interface{}) error {
	return c.notifyWithScope(method, args, nil)
}

// NotifyContext is like Notify but explicitly associates the notification with
// the top-level request whose context the handler received (see
// Server.HandleContext). If the context carries no request scope, NotifyContext
// behaves like Notify.
func (c *Client) NotifyContext(ctx context.Context, method string, args interface{}) error {
	return c.notifyWithScope(method, args, scopeFromContext(ctx))
}

func (c *Client) notifyWithScope(method string, args interface{}, scope *requestScope) error {
	c.sending.Lock()
	defer c.sending.Unlock()

	c.mutex.Lock()
	closed := c.shutdown || c.closing
	c.mutex.Unlock()
	if closed {
		return ErrShutdown
	}
	// Notifications have no reply to drain, so during a graceful shutdown they
	// are only allowed when explicitly associated with an in-flight request.
	if c.server && c.gate != nil && c.gate.isDraining() {
		if !c.gate.allowAssociatedReverse(c, scope) {
			return ErrShutdown
		}
	}
	if c.gate != nil && c.gate.isForced() {
		return ErrShutdown
	}

	c.request.Seq = 0
	c.request.Method = method
	return c.codec.WriteRequest(&c.request, args)
}
