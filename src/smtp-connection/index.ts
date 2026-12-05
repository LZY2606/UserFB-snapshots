import * as packageData from '../package-info.js';
import { EventEmitter } from 'node:events';
import net from 'node:net';
import tls from 'node:tls';
import type { LookupOptions } from 'node:dns';
import os from 'node:os';
import crypto from 'node:crypto';
import DataStream from './data-stream.js';
import { PassThrough, type Readable } from 'node:stream';
import * as shared from '../shared/index.js';
import { parseServerMessageId } from './server-message-id.js';
import { ERR_ACCESS_DENIED, isPermanentResponseCode, isTransientError, type Callback, type NodemailerError, type ResultCallback } from '../errors.js';
import type XOAuth2 from '../xoauth2/index.js';
import type { XOAuth2Options } from '../xoauth2/index.js';

// default timeout values in ms
const CONNECTION_TIMEOUT = 2 * 60 * 1000; // how much to wait for the connection to be established
const SOCKET_TIMEOUT = 10 * 60 * 1000; // how much to wait for socket inactivity before disconnecting the client
const GREETING_TIMEOUT = 30 * 1000; // how much to wait after connection is established but SMTP greeting is not receieved
const DNS_TIMEOUT = 30 * 1000; // how much to wait for resolveHostname
const CLOSE_TIMEOUT = 5 * 1000; // how much to wait for the server to close its side after we closed ours
const KEEPALIVE_DELAY = 30 * 1000; // idle time before TCP keepalive probes start, keeps NAT mappings of idle connections alive
const TEARDOWN_NOOP = () => {}; // reusable no-op handler for absorbing errors during socket teardown

// Random order, so that connections spread over the addresses of a host
function shuffle<T>(list: T[]): T[] {
    const result = list.slice();
    for (let i = result.length - 1; i > 0; i--) {
        const j = Math.floor(Math.random() * (i + 1));
        [result[i], result[j]] = [result[j], result[i]];
    }
    return result;
}

// Every timeout is reported with the ETIMEDOUT code, timeoutType tells which one it was
function timeoutError(message: string, timeoutType: NonNullable<NodemailerError['timeoutType']>): NodemailerError {
    const err: NodemailerError = new Error(message);
    err.timeoutType = timeoutType;
    return err;
}

// how many bytes a single server response may occupy while it is still being received.
// Generous compared to any real reply, it only stops a peer that never completes one
const MAX_RESPONSE_SIZE = 1024 * 1024;

/**
 * Custom authentication handlers keyed by (case insensitive) SASL method name
 */
export type SMTPConnectionCustomAuthHandlers = { [method: string]: SMTPConnectionCustomAuthHandler };

/**
 * Options for the SMTP connection, see the SMTPConnection class description
 */
export interface SMTPConnectionOptions {
    /** Port to connect to, defaults to 587, or to 465 when secure is set */
    port?: number | string | undefined;
    /** Hostname or IP address to connect to, defaults to 'localhost' */
    host?: string | undefined;
    /** Use TLS from the start */
    secure?: boolean | undefined;
    /** Marks the provided socket as already upgraded to TLS */
    secured?: boolean | undefined;
    /** Server name for SNI, defaults to host when that is not an IP address */
    servername?: string | undefined;
    /** Ignore STARTTLS even when the server advertises it, has no effect when requireTLS is set */
    ignoreTLS?: boolean | undefined;
    /** Force STARTTLS, fail when the server does not support it. Takes precedence over ignoreTLS and opportunisticTLS */
    requireTLS?: boolean | undefined;
    /** Continue unencrypted when the STARTTLS upgrade fails, has no effect when requireTLS is set */
    opportunisticTLS?: boolean | undefined;
    /** Name of the client server, sent with EHLO/HELO, CRLF is stripped */
    name?: string | undefined;
    /** Outbound address to bind to */
    localAddress?: string | undefined;
    /** Time to wait in ms for the connection to establish, defaults to 2 minutes */
    connectionTimeout?: number | undefined;
    /** Time to wait in ms until the greeting is received, defaults to 30 seconds */
    greetingTimeout?: number | undefined;
    /** Time of inactivity in ms until the connection is closed, defaults to 10 minutes */
    socketTimeout?: number | undefined;
    /** Time in ms to wait for the peer to close after ending the socket, defaults to 5 seconds. Set to 0 to destroy it immediately */
    socketCloseTimeout?: number | undefined;
    /** Largest single server response to accept in bytes, defaults to 1 MB */
    maxResponseSize?: number | undefined;
    /** Time to wait in ms for the DNS requests to be resolved, defaults to 30 seconds */
    dnsTimeout?: number | undefined;
    /** Use LMTP instead of SMTP */
    lmtp?: boolean | undefined;
    /** Bunyan compatible logger interface, true for the default console logger */
    logger?: shared.ExternalLogger | boolean | undefined;
    /** Pass SMTP traffic, including the message data, to the logger */
    debug?: boolean | undefined;
    /** Pass SMTP commands and responses to the logger */
    transactionLog?: boolean | undefined;
    /** Options for tls.connect */
    tls?: tls.ConnectionOptions | undefined;
    /** Existing socket to use instead of creating a new one, not connected yet */
    socket?: net.Socket | undefined;
    /** Already opened connection to use instead of creating a new one */
    connection?: net.Socket | undefined;
    /** Count loopback interfaces when checking which address families are usable */
    allowInternalNetworkInterfaces?: boolean | undefined;
    /** Logger component name, defaults to 'smtp-connection' */
    component?: string | undefined;
    /** Custom authentication handlers keyed by method name */
    customAuth?: SMTPConnectionCustomAuthHandlers | undefined;
}

/**
 * User and password credentials resolved for a SASL mechanism
 */
export interface SMTPConnectionCredentials {
    user?: string | undefined;
    pass?: string | undefined;
    /** Extra options for the authentication method, copied from the auth object */
    options?: { [key: string]: any } | undefined;
}

/**
 * Authentication data for login()
 */
export interface SMTPConnectionAuth {
    /** Authentication type, informational */
    type?: string | undefined;
    /** SASL method to use, false or unset picks the first supported one (PLAIN if none is advertised) */
    method?: string | false | undefined;
    user?: string | undefined;
    pass?: string | undefined;
    /** Extra options for the authentication method */
    options?: { [key: string]: any } | undefined;
    /** XOAuth2 token generator, selects XOAUTH2 when no method is set */
    oauth2?: XOAuth2 | undefined;
    /** Credentials for the SASL mechanism, filled in from user and pass when missing */
    credentials?: SMTPConnectionCredentials | undefined;
    /** Custom authentication handlers receive the auth object as is, so it may carry any other value */
    [key: string]: any;
}

/**
 * A parsed server reply, handed to the sendCommand callback of a custom authentication handler
 */
export interface SMTPConnectionCustomAuthResponse {
    /** The command that was sent */
    command: string;
    /** Raw server response */
    response: string;
    /** Numeric status code, 0 if the response did not start with one */
    status: number;
    /** Enhanced status code, if any */
    code?: string | undefined;
    /** Response text without the status codes */
    text: string;
}

/**
 * Callback for a command sent by a custom authentication handler
 */
export type SMTPConnectionCustomAuthCommandCallback = (err: Error | null, data: SMTPConnectionCustomAuthResponse) => void;

/**
 * The auth object as a custom authentication handler sees it: the object handed to login()
 * with the credentials filled in from its user and pass values
 */
export interface SMTPConnectionCustomAuthData extends SMTPConnectionAuth {
    /** The user and pass values of the auth object, the way @types/nodemailer declared them */
    credentials: SMTPConnectionCredentials & { user: string; pass: string };
}

/**
 * The object a custom authentication handler is run with
 */
export interface SMTPConnectionCustomAuthContext {
    /** The auth object handed to login(), with the credentials filled in */
    auth: SMTPConnectionCustomAuthData;
    /** Selected authentication method name */
    method: string;
    /** SMTP extensions the server advertised */
    extensions: string[];
    /** SASL methods the server advertised */
    authMethods: string[];
    /** Maximum message size the server accepts, false when not advertised */
    maxAllowedSize: number | false;
    /** Sends a command to the server and resolves with the parsed reply */
    sendCommand(cmd: string): Promise<SMTPConnectionCustomAuthResponse>;
    /** Sends a command to the server and hands the parsed reply to the callback */
    sendCommand(cmd: string, done: SMTPConnectionCustomAuthCommandCallback): void;
    /** Marks the user as authenticated */
    resolve(): void;
    /** Fails the authentication with an error */
    reject(err: Error | string): void;
}

/**
 * A custom authentication handler. Calls resolve() or reject() on the context, or returns a
 * promise that settles the authentication. Any other return value is ignored
 */
export type SMTPConnectionCustomAuthHandler = (ctx: SMTPConnectionCustomAuthContext) => unknown;

/**
 * An envelope address, either a plain string or an object with an address property
 */
export interface SMTPEnvelopeAddress {
    address?: string | undefined;
    name?: string | undefined;
    /**
     * Delivery status notification settings for this recipient (RFC 3461). A recipient
     * without its own dsn uses the envelope level dsn. `ret` selects the SMTP transaction
     * this recipient is delivered in, `notify` and `recipient` become NOTIFY and ORCPT
     * on its RCPT TO. This value is an SMTP envelope field only, it is never written to
     * the To, Cc or Bcc headers
     */
    dsn?: SMTPEnvelopeDsn | undefined;
}

/**
 * DSN parameters for the envelope (RFC 3461)
 */
export interface SMTPEnvelopeDsn {
    /** Return either 'HDRS' (headers) or 'FULL' (body) with the notification */
    ret?: string | null | undefined;
    /** Alias of ret */
    return?: string | undefined;
    /** Envelope identifier, sent as ENVID */
    envid?: string | null | undefined;
    /** Alias of envid */
    id?: string | undefined;
    /** When to notify: 'NEVER', or any combination of 'SUCCESS', 'FAILURE' and 'DELAY' */
    notify?: string | string[] | null | undefined;
    /** Original recipient, sent as ORCPT */
    recipient?: string | undefined;
    /** Alias of recipient, in the 'rfc822;address' form */
    orcpt?: string | null | undefined;
}

/**
 * A single DSN notify value
 */
export type SMTPEnvelopeDsnNotify = 'NEVER' | 'SUCCESS' | 'FAILURE' | 'DELAY';

/**
 * Why a DSN option was not used for a message, see SMTPConnectionSendInfo.dsn
 */
export type SMTPConnectionDsnSkippedReason = 'unsupported';

/**
 * A DSN option the server could not be given
 */
export interface SMTPConnectionDsnSkipped {
    /** Which option was not used: the envelope level DSN, or a recipient's DSN */
    scope: 'envelope' | 'recipient';
    /** Recipient address the option belongs to, unset for the envelope level DSN */
    recipient?: string | undefined;
    /** Why the option was not used, the server does not support DSN */
    reason: SMTPConnectionDsnSkippedReason;
    /** The DSN parameters that were not used, for example 'RET=FULL' or 'NOTIFY=SUCCESS' */
    options: string[];
}

/**
 * A recipient as delivered, in the order of the original SMTP envelope `to` value
 */
export interface SMTPConnectionRecipientResult {
    /** Recipient address, as it was in the envelope */
    address: string;
    /** Which SMTP transaction carried the recipient, indexing SMTPConnectionSendInfo.transactions */
    transaction: number;
    /** Position of this recipient in the original envelope `to` value */
    index: number;
    /**
     * Delivery state of this recipient: `pending` when its transaction was never attempted,
     * `rejected` when the server refused RCPT TO, `failed` when the server refused the message
     * DATA, `accepted` when the server took the message with this recipient
     */
    status: 'pending' | 'rejected' | 'failed' | 'accepted';
    /** Server response for the step that decided the state, when there was one */
    response?: string | undefined;
    /** The error for a rejected or failed recipient */
    error?: NodemailerError | undefined;
}

/**
 * State of one SMTP transaction, one MAIL FROM .. DATA unit. Recipients whose effective RET
 * differs cannot share a transaction, so one logical message may need several
 */
export interface SMTPConnectionTransactionResult {
    /** RET parameter of the transaction, null when it carried no DSN */
    ret: string | null;
    /**
     * How far the transaction got: `pending` when it was never attempted, `rejected` when the
     * server refused MAIL FROM or every RCPT TO, `failed` when it refused DATA, and `accepted`
     * when it took the message
     */
    status: 'pending' | 'rejected' | 'failed' | 'accepted';
    /** Recipients of this transaction, as their envelope addresses */
    recipients: string[];
    /** Server response for the step that decided the state, when there was one */
    response?: string | undefined;
    /** The error when the transaction was rejected or failed */
    error?: NodemailerError | undefined;
}

/**
 * Envelope object accepted by send()
 */
export interface SMTPEnvelope {
    /** Sender address, false for the null sender of a bounce message (MAIL FROM:<>) */
    from?: string | SMTPEnvelopeAddress | false | undefined;
    /** Recipient address or addresses */
    to?: string | SMTPEnvelopeAddress | Array<string | SMTPEnvelopeAddress> | undefined;
    /**
     * Per-recipient entries with their own dsn settings, in envelope order. When set, this
     * decides the recipients and `to` is only the plain address list. A MimeNode envelope
     * that carries DSN-tagged recipients yields this field
     */
    recipients?: Array<string | SMTPEnvelopeAddress> | undefined;
    /** Message size in bytes, sent as the SIZE parameter when the server supports it */
    size?: number | string | undefined;
    /** DSN parameters, sent when the server supports the DSN extension */
    dsn?: SMTPEnvelopeDsn | undefined;
    /** Declare BODY=8BITMIME when the server supports it */
    use8BitMime?: boolean | undefined;
    /** RFC 8689: send the REQUIRETLS parameter, requires a TLS connection and server support */
    requireTLSExtensionEnabled?: boolean | undefined;
}

/**
 * The effective DSN of one recipient, and whether the caller gave that recipient its own
 * @internal
 */
interface SMTPConnectionRecipientDsn {
    dsn: SMTPEnvelopeDsn | null;
    /** The normalized dsn the caller gave this recipient, null when it inherits the envelope one */
    ownDsn: SMTPEnvelopeDsn | null;
}

/**
 * One recipient of a planned SMTP transaction
 * @internal
 */
interface SMTPConnectionPlannedRecipient {
    address: string;
    /** Effective DSN settings of this recipient, null when it has none */
    dsn: SMTPEnvelopeDsn | null;
    /** Position in the original envelope `to` value */
    index: number;
    /** The result entry this recipient fills in */
    result: SMTPConnectionRecipientResult;
}

/**
 * One MAIL FROM .. DATA unit of a message. Recipients whose effective RET differs can not
 * share a transaction, so they are split into one of these each
 * @internal
 */
interface SMTPConnectionPlannedTransaction {
    /** RET parameter of the transaction, null when there is none */
    ret: string | null;
    /** ENVID parameter, shared by every transaction of the message */
    envid: string | null;
    recipients: SMTPConnectionPlannedRecipient[];
    result: SMTPConnectionTransactionResult;
}

/**
 * A transaction as it is being sent
 * @internal
 */
interface SMTPConnectionActiveTransaction {
    plan: SMTPConnectionPlannedTransaction;
    pipelined: boolean;
    /** Recipients still waiting for RCPT TO */
    rcptQueue: SMTPConnectionPlannedRecipient[];
    /** Recipients whose RCPT TO reply has not arrived yet */
    recipientQueue: SMTPConnectionPlannedRecipient[];
    accepted: SMTPConnectionPlannedRecipient[];
    rejected: SMTPConnectionPlannedRecipient[];
    rejectedErrors: NodemailerError[];
    mailError?: NodemailerError | undefined;
    /** The message stream the transaction is reading, so close() can stop it @internal */
    messageStream?: Readable | false | undefined;
    /** The last command sent in this transaction, used to name the step that decided its state @internal */
    lastReply?: string | undefined;
}

/**
 * The envelope as tracked by the connection while a message is being sent. The from and to
 * values are normalized to strings and the recipient bookkeeping is added by _setEnvelope
 */
export interface SMTPConnectionEnvelope extends SMTPEnvelope {
    from?: string | undefined;
    to?: string[] | undefined;
    /** Recipients still waiting for RCPT TO, the transaction currently being attempted @internal */
    rcptQueue: string[];
    /** Recipients the server rejected */
    rejected: string[];
    /** Errors for the rejected recipients */
    rejectedErrors: NodemailerError[];
    /** Recipients the server accepted */
    accepted: string[];
    /** MAIL FROM, RCPT TO and DATA were sent at once, the replies are read afterwards @internal */
    pipelined?: boolean | undefined;
    /** The MAIL FROM failure of a pipelined envelope, reported once the DATA reply is in @internal */
    mailError?: NodemailerError | undefined;
    /** The transactions to attempt, in order @internal */
    transactions?: SMTPConnectionPlannedTransaction[] | undefined;
    /** One result per original recipient, filled in as the transactions run @internal */
    recipientResults?: SMTPConnectionRecipientResult[] | undefined;
    /** DSN options the server could not be given @internal */
    dsnSkipped?: SMTPConnectionDsnSkipped[] | undefined;
    /** True when the server advertised DSN @internal */
    dsnSupported?: boolean | undefined;
    /** The transaction currently being attempted @internal */
    activeTransaction?: SMTPConnectionActiveTransaction | false | undefined;
}

/**
 * The recipient bookkeeping of a sent message, known once the envelope is accepted
 */
export interface SMTPConnectionEnvelopeInfo {
    /** Recipients the server accepted */
    accepted: string[];
    /** Recipients the server rejected */
    rejected: string[];
    /** EHLO response lines, without the greeting line */
    ehlo?: string[] | undefined;
    /** Errors for the rejected recipients */
    rejectedErrors?: NodemailerError[] | undefined;
}

/**
 * Result of a sent message
 */
export interface SMTPConnectionSendInfo extends SMTPConnectionEnvelopeInfo {
    /** Time in ms spent on the envelope commands */
    envelopeTime: number;
    /** Time in ms spent on streaming the message */
    messageTime: number;
    /** Size of the encoded message in bytes */
    messageSize: number;
    /** Final server response for the message, the last transaction that got a reply */
    response: string;
    /**
     * Message-ID the server gave the message, with angle brackets, when its final reply names
     * one in a known format (Microsoft 365 and Outlook.com, Amazon SES). Such a server replaces
     * the Message-ID header, so the delivered copy carries this id instead of messageId
     */
    serverMessageId?: string | undefined;
    /**
     * One result per SMTP transaction, in the order they were attempted. A message whose
     * recipients use different RET values is delivered in several transactions; with a single
     * RET there is one entry
     */
    transactions?: SMTPConnectionTransactionResult[] | undefined;
    /**
     * One result per original envelope recipient, in the order of the envelope `to` value.
     * The same address listed twice, even with the same DSN settings, yields two entries
     */
    recipients?: SMTPConnectionRecipientResult[] | undefined;
    /**
     * DSN options that were not used because the server does not support DSN. Delivery itself
     * went ahead without them
     */
    dsn?: SMTPConnectionDsnSkipped[] | undefined;
}

/**
 * Callback for send(), receives the result once the server accepted the message. The error
 * path hands over the error alone
 */
export type SMTPConnectionSendCallback = Callback<SMTPConnectionSendInfo>;

/**
 * Callback for the envelope commands, receives the recipient bookkeeping once the server
 * accepted the DATA command @internal
 */
export type SMTPConnectionEnvelopeCallback = ResultCallback<SMTPConnectionEnvelopeInfo>;

/**
 * Callback for login() and reset(), the result is true on success
 */
export type SMTPConnectionCallback = (err: NodemailerError | null, result?: boolean) => void;

/**
 * Callback for the message data response, yields the server response text
 */
export type SMTPConnectionResponseCallback = (err: NodemailerError | null, response?: string) => void;

/**
 * Callback for connect(), run once the SMTP handshake is finished
 */
export type SMTPConnectionConnectCallback = (err?: NodemailerError) => void;

/**
 * State of the send() in flight
 * @internal
 */
interface SMTPConnectionPendingSend {
    callback: ResultCallback<SMTPConnectionSendInfo>;
    /**
     * The message to send: a stream, a Buffer, or a function that produces a fresh stream for
     * each attempt. A message split into several transactions needs a stream per transaction,
     * since the encoded bytes of one transaction are consumed by that transaction
     */
    stream: Readable | Buffer | string | (() => Readable) | false;
    onStreamError: (err: Error) => void;
    /** When the DATA of the current transaction started, for the messageTime @internal */
    messageStartedAt?: number | undefined;
}

/**
 * Options handed to net.connect or tls.connect, resolved hostname values are merged in
 */
export interface SMTPConnectionConnectOptions extends tls.ConnectionOptions {
    port: number;
    host: string;
    /** Outbound address to bind to */
    localAddress?: string | undefined;
    /** Count loopback interfaces when resolving the hostname */
    allowInternalNetworkInterfaces?: boolean | undefined;
    /** DNS lookup timeout in ms */
    timeout?: number | undefined;
    /** Try the resolved addresses in turn, see net.connect */
    autoSelectFamily?: boolean | undefined;
    /** Time in ms an address gets before the next one is tried, see net.connect */
    autoSelectFamilyAttemptTimeout?: number | undefined;
    /** Hands the resolved addresses to net.connect */
    lookup?: net.LookupFunction | undefined;
}

/**
 * A queued handler for the next server response
 */
export type SMTPConnectionResponseAction = (str: string) => void;

/**
 * Re-interpret a server response stored in fake 8-bit byte-container form
 * (the result of chunk.toString('binary') in _onData) as UTF-8.
 *
 * Server reply text has no formally defined charset (RFC 5321 §4.2.1), but
 * modern MTAs commonly use UTF-8. The byte-container plumbing in _onData is
 * required to reassemble multi-byte sequences split across socket chunks;
 * this helper performs the actual decode at the line boundary, falling back
 * to the byte-container form when the bytes are not valid UTF-8 so that
 * legacy 8-bit replies are still recoverable byte-for-byte.
 */
function decodeServerResponse(str: string): string {
    if (!str) {
        return str;
    }
    const utf8 = Buffer.from(str, 'binary').toString('utf8');
    // The input is a byte container (each char is in U+0000..U+00FF) so it can never
    // already contain U+FFFD; any \uFFFD in the result was inserted by Node's UTF-8
    // decoder for invalid bytes, which means we should return the original bytes intact.
    return utf8.includes('\uFFFD') ? str : utf8;
}

/**
 * True when the last line of a queued reply is a continuation ("250-..."), which means
 * the rest of the reply is still on its way.
 *
 * Called with the byte-container form the queue holds (see _onData): the check only looks
 * at leading ASCII digits and '-' of the last line, and a UTF-8 continuation byte is never
 * 0x0A, so line boundaries and the tested prefix are the same before and after decoding.
 * The last line is read with lastIndexOf rather than split() because a queue entry may hold
 * a whole multiline reply and only its final line matters.
 */
function isPartialResponse(str: string): boolean {
    return isPartialLine(str.slice(str.lastIndexOf('\n') + 1));
}

/**
 * True when a single reply line is a continuation ("250-..."). Used where the line is
 * already known to be one line, which skips the scan isPartialResponse needs to find the
 * last line of a whole reply.
 */
function isPartialLine(line: string): boolean {
    return /^\d+-/.test(line);
}

/**
 * The log form of a command a custom authentication handler sends. Such a command carries
 * the credentials in whatever shape its mechanism uses, so only an AUTH verb with its
 * mechanism name is kept, the way the built-in mechanisms hide their own secrets.
 *
 * @param cmd Command the handler sends
 * @return What the transaction log gets instead
 */
function maskAuthCommand(cmd: string): string {
    const match = (cmd || '').toString().match(/^AUTH\s+[^\s]+/i);
    if (!match) {
        return '/* secret */';
    }
    return match[0].length === cmd.length ? cmd : match[0] + ' /* secret */';
}

/**
 * Generates a SMTP connection object
 *
 * Optional options object takes the following possible properties:
 *
 *  * **port** - is the port to connect to (defaults to 587 or 465)
 *  * **host** - is the hostname or IP address to connect to (defaults to 'localhost')
 *  * **secure** - use SSL
 *  * **ignoreTLS** - ignore server support for STARTTLS (has no effect when requireTLS is set)
 *  * **requireTLS** - forces the client to use STARTTLS, takes precedence over ignoreTLS and opportunisticTLS
 *  * **name** - the name of the client server
 *  * **localAddress** - outbound address to bind to (see: http://nodejs.org/api/net.html#net_net_connect_options_connectionlistener)
 *  * **greetingTimeout** - Time to wait in ms until greeting message is received from the server (defaults to 30 seconds)
 *  * **connectionTimeout** - how many milliseconds to wait for the connection to establish (defaults to 2 minutes)
 *  * **socketTimeout** - Time of inactivity until the connection is closed (defaults to 10 minutes)
 *  * **socketCloseTimeout** - Time in ms to wait for the peer to close after ending the socket (defaults to 5 seconds, 0 destroys immediately)
 *  * **maxResponseSize** - Largest single server response to accept in bytes (defaults to 1 MB)
 *  * **dnsTimeout** - Time to wait in ms for the DNS requests to be resolved (defaults to 30 seconds)
 *  * **lmtp** - if true, uses LMTP instead of SMTP protocol
 *  * **logger** - bunyan compatible logger interface
 *  * **debug** - if true pass SMTP traffic to the logger
 *  * **tls** - options for createCredentials
 *  * **socket** - existing socket to use instead of creating a new one (see: http://nodejs.org/api/net.html#net_class_net_socket)
 *  * **secured** - boolean indicates that the provided socket has already been upgraded to tls
 *
 * @constructor
 * @namespace SMTP Client module
 * @param [options] Option properties
 */
class SMTPConnection extends EventEmitter {
    id: string;
    stage: 'init' | 'connected';
    options: SMTPConnectionOptions;
    secureConnection: boolean;
    alreadySecured: boolean;
    port: number;
    host: string;
    servername: string | false;
    allowInternalNetworkInterfaces: boolean;
    name: string;
    logger: shared.Logger;
    customAuth: Map<string, SMTPConnectionCustomAuthHandler>;

    /**
     * Expose version nr, just for the reference
     */
    version: string;

    /**
     * If true, then the user is authenticated
     */
    authenticated: boolean;

    /**
     * If set to true, this instance is no longer active
     * @private
     */
    destroyed: boolean;

    /**
     * Defines if the current connection is secure or not. If not,
     * STARTTLS can be used if available
     * @private
     */
    secure: boolean;

    /**
     * Store incomplete messages coming from the server
     * @internal
     */
    _remainder: string;

    /**
     * Unprocessed responses from the server
     * @internal
     */
    _responseQueue: string[];

    /**
     * True while the last entry of _responseQueue is a partial reply that is still
     * being assembled from continuation lines
     * @internal
     */
    _responsePartial: boolean;

    lastServerResponse: string | false;

    /**
     * The socket connecting to the server
     * @public
     */
    _socket: net.Socket | false | null;

    /**
     * Lists supported auth mechanisms
     * @internal
     */
    _supportedAuth: string[];

    /**
     * Set to true, if EHLO response includes "AUTH".
     * If false then authentication is not tried
     */
    allowsAuth: boolean;

    /**
     * Includes current envelope (from, to)
     * @internal
     */
    _envelope: SMTPConnectionEnvelope | false;

    /**
     * Lists supported extensions
     * @internal
     */
    _supportedExtensions: string[];

    /**
     * Defines the maximum allowed size for a single message
     * @internal
     */
    _maxAllowedSize: number;

    /**
     * Function queue to run if a data chunk comes from the server
     * @internal
     */
    _responseActions: SMTPConnectionResponseAction[];

    /**
     * Timer of the connection phase in progress: connecting, the greeting or a TLS upgrade
     * @internal
     */
    _phaseTimer: NodeJS.Timeout | false;

    /**
     * EHLO response received before STARTTLS, applied only if the session stays in plaintext
     * @internal
     */
    _plaintextEhlo: string | false;

    /**
     * If the socket is deemed already closed
     * @internal
     */
    _destroyed: boolean;

    /**
     * If the socket is already being closed
     * @internal
     */
    _closing: boolean;

    /**
     * Message DATA stream currently piped to the socket, if any. Tracked so
     * close() can unpipe it before tearing the socket down.
     * @internal
     */
    _currentDataStream: DataStream | false;
    /**
     * The send() in flight: its callback, settled by _onError(), and the message stream with its
     * 'error' listener, detached by close()
     * @internal
     */
    _pendingSend: SMTPConnectionPendingSend | false;

    /** The message bytes of the first transaction, used again by every later transaction @internal */
    _messageReplay: Buffer | string | false;
    /** When the envelope of the current message started, for envelopeTime @internal */
    _envelopeStartedAt: number;
    /** When the DATA of the current message started, for messageTime @internal */
    _messageStartedAt: number;
    /** Size of the encoded message of the current message @internal */
    _messageSize: number;
    /** Final server reply for the message, the DATA reply of the last transaction that got one @internal */
    _lastTransactionResponse: string | false;
    /** True when some envelope address of the current message needs SMTPUTF8 @internal */
    _envelopeUseSmtpUtf8: boolean;
    /** The callback handed to _setEnvelope, called once the whole message is handled @internal */
    _envelopeCallback: SMTPConnectionEnvelopeCallback | false;

    /**
     * Callback handed to connect(), cleared once the handshake finishes
     * @internal
     */
    _connectCallback: SMTPConnectionConnectCallback | false;

    /**
     * Callbacks for socket's listeners
     * @internal
     */
    _onSocketData: (chunk: Buffer) => void;
    /** @internal */
    _onSocketError: (error: Error) => void;
    /** @internal */
    _onSocketClose: () => void;
    /** @internal */
    _onSocketEnd: () => void;
    /** @internal */
    _onSocketTimeout: () => void;

    /**
     * Connection-phase error handler (supports fallback to alternative addresses)
     * @internal
     */
    _onConnectionSocketError: (err: Error) => void;

    /** Time by which the connection has to be established, DNS lookup included @internal */
    _connectionDeadline?: number | undefined;
    /** When connecting started, set by a transport that connected a proxy for this connection first @internal */
    _connectStartedAt?: number | undefined;
    /** connect() was called, it may be called only once @internal */
    _connectCalled?: boolean | undefined;

    /**
     * Authentication data, set by login()
     * @internal
     */
    _auth!: SMTPConnectionAuth;

    /**
     * Selected SASL method, set by login()
     * @internal
     */
    _authMethod!: string | false;

    /**
     * True while the STARTTLS upgrade is in progress
     * @private
     */
    upgrading?: boolean | undefined;

    /**
     * EHLO response lines, without the greeting line
     * @internal
     */
    _ehloLines?: string[] | undefined;

    /**
     * True if SMTPUTF8 was declared for the current envelope
     * @internal
     */
    _usingSmtpUtf8?: boolean | undefined;

    /**
     * True if BODY=8BITMIME was declared for the current envelope
     * @internal
     */
    _using8BitMime?: boolean | undefined;

    constructor(options?: SMTPConnectionOptions) {
        super(options as ConstructorParameters<typeof EventEmitter>[0]);

        this.id = crypto.randomBytes(8).toString('base64').replace(/\W/g, '');
        this.stage = 'init';

        this.options = options || {};

        if (this.options.requireTLS && (this.options.ignoreTLS || this.options.opportunisticTLS)) {
            // requireTLS wins, a contradictory configuration must not quietly fall back to plaintext.
            // Copied so the caller's (possibly shared) options object is left as it was
            this.options = Object.assign({}, this.options, { ignoreTLS: false, opportunisticTLS: false });
        }

        this.secureConnection = !!this.options.secure;
        this.alreadySecured = !!this.options.secured;

        this.port = Number(this.options.port) || (this.secureConnection ? 465 : 587);
        this.host = this.options.host || 'localhost';

        this.servername = this.options.servername ? this.options.servername : !net.isIP(this.host) ? this.host : false;

        this.allowInternalNetworkInterfaces = this.options.allowInternalNetworkInterfaces || false;

        if (typeof this.options.secure === 'undefined' && this.port === 465) {
            // if secure option is not set but port is 465, then default to secure
            this.secureConnection = true;
        }

        this.name = (this.options.name || this._getHostname()).toString().replace(/[\r\n]+/g, '');

        this.logger = shared.getLogger(this.options, {
            component: this.options.component || 'smtp-connection',
            sid: this.id
        });

        this.customAuth = new Map();
        for (const key of Object.keys(this.options.customAuth || {})) {
            const mapKey = (key || '').toString().trim().toUpperCase();
            if (mapKey) {
                this.customAuth.set(mapKey, (this.options.customAuth as SMTPConnectionCustomAuthHandlers)[key]);
            }
        }

        this.version = packageData.version;

        this.authenticated = false;

        this.destroyed = false;

        this.secure = !!this.secureConnection;

        this._remainder = '';

        this._responseQueue = [];

        this._responsePartial = false;

        this.lastServerResponse = false;

        this._socket = false;

        this._supportedAuth = [];

        this.allowsAuth = false;

        this._envelope = false;

        this._supportedExtensions = [];

        this._maxAllowedSize = 0;

        this._responseActions = [];

        this._phaseTimer = false;

        this._plaintextEhlo = false;

        this._destroyed = false;

        this._closing = false;

        this._currentDataStream = false;
        this._pendingSend = false;
        this._messageReplay = false;
        this._envelopeStartedAt = 0;
        this._messageStartedAt = 0;
        this._messageSize = 0;
        this._lastTransactionResponse = false;
        this._envelopeUseSmtpUtf8 = false;
        this._envelopeCallback = false;
        this._connectCallback = false;

        this._onSocketData = chunk => this._onData(chunk);
        this._onSocketError = error => this._onError(error, 'ESOCKET', false, 'CONN');
        this._onSocketClose = () => this._onClose();
        this._onSocketEnd = () => this._onEnd();
        this._onSocketTimeout = () => this._onTimeout();

        this._onConnectionSocketError = err => this._onError(err, 'ESOCKET', false, 'CONN');
    }

    /**
     * Creates a connection to a SMTP server and sets up connection
     * listener
     */
    connect(connectCallback?: SMTPConnectionConnectCallback): void {
        if (this._connectCalled && !this._destroyed) {
            // A connection is opened once. A second call would open a second socket over the
            // first one and run the session handlers of both against the same state
            const err = this._formatError('Cannot connect - connect() was already called for this connection', 'ECONNECTION', false, 'API');
            if (typeof connectCallback === 'function') {
                setImmediate(() => connectCallback(err));
                return;
            }
            this.logger.warn({ tnx: 'smtp' }, '%s', err.message);
            return;
        }
        this._connectCalled = true;

        if (typeof connectCallback === 'function') {
            this._connectCallback = connectCallback;
            this.once('connect', () => {
                this._connectCallback = false;
                this.logger.debug(
                    {
                        tnx: 'smtp'
                    },
                    'SMTP handshake finished'
                );
                connectCallback();
            });

            const isDestroyedMessage = this._isDestroyedMessage('connect');
            if (isDestroyedMessage) {
                return connectCallback(this._formatError(isDestroyedMessage, 'ECONNECTION', false, 'CONN'));
            }
        }

        // connectionTimeout covers the whole of connecting: the DNS lookup and every address tried
        const connectionTimeout = this.options.connectionTimeout || CONNECTION_TIMEOUT;
        // a transport that first opened a proxy connection for this one sets when that started
        this._connectionDeadline = (this._connectStartedAt || Date.now()) + connectionTimeout;

        let opts: SMTPConnectionConnectOptions = {
            port: this.port,
            host: this.host,
            allowInternalNetworkInterfaces: this.allowInternalNetworkInterfaces,
            timeout: Math.min(this.options.dnsTimeout || DNS_TIMEOUT, connectionTimeout)
        };

        if (this.options.localAddress) {
            opts.localAddress = this.options.localAddress;
        }

        if (this.options.connection) {
            // connection is already opened
            this._socket = this.options.connection;
            this._setupConnectionHandlers();

            if (this.secureConnection && !this.alreadySecured) {
                setImmediate(() =>
                    this._upgradeConnection(err => {
                        if (err) {
                            this._onError(new Error('Error initiating TLS - ' + (err.message || err)), 'ETLS', false, 'CONN');
                            return;
                        }
                        this._onConnect();
                    })
                );
            } else {
                setImmediate(() => this._onConnect());
            }
            return;
        } else if (this.options.socket) {
            // socket object is set up but not yet connected
            this._socket = this.options.socket;
            return this._resolveAndConnect(opts, _resolved => {
                if (this._destroyed || this._closing) {
                    return;
                }
                try {
                    (this._socket as net.Socket).connect(this.port, this.host, () => {
                        // a `secure` connection over a caller-provided socket must still
                        // perform the TLS handshake, otherwise AUTH and the message body
                        // would be sent in cleartext despite the caller requesting TLS
                        if (this.secureConnection && !this.alreadySecured) {
                            return this._upgradeConnection(err => {
                                if (err) {
                                    this._onError(new Error('Error initiating TLS - ' + (err.message || err)), 'ETLS', false, 'CONN');
                                    return;
                                }
                                this._onConnect();
                            });
                        }

                        this._onConnect();
                    });
                    this._setupConnectionHandlers();
                } catch (E: any) {
                    setImmediate(() => this._onError(E, 'ECONNECTION', false, 'CONN'));
                    return;
                }
            });
        } else {
            if (this.secureConnection) {
                Object.assign(opts, this.options.tls || {});

                // ensure servername for SNI
                if (this.servername && !opts.servername) {
                    opts.servername = this.servername;
                }
            }

            return this._resolveAndConnect(opts, resolved => {
                let addresses = resolved._addresses || [];
                if (opts.localAddress) {
                    // a socket bound to an address of one family can not reach the other one
                    const localFamily = net.isIPv6(opts.localAddress) ? 6 : 4;
                    const sameFamily = addresses.filter(addr => net.isIP(addr) === localFamily);
                    addresses = sameFamily.length ? sameFamily : addresses;
                }

                if (addresses.length > 1) {
                    // net.connect tries the addresses in turn and moves on to the next one when an
                    // attempt fails or takes too long. With both families it starts on IPv6 and
                    // alternates (RFC 8305), so a host with a broken IPv6 path costs a fraction of
                    // a second instead of a whole connection timeout
                    const ipv6 = addresses.filter(addr => net.isIPv6(addr));
                    const ipv4 = addresses.filter(addr => !net.isIPv6(addr));
                    const ordered = shuffle(ipv6).concat(shuffle(ipv4));
                    opts.host = this.host;
                    opts.autoSelectFamily = true;
                    if (!ipv6.length || !ipv4.length) {
                        // a slow address of the only family gets its share of the time, not the
                        // quarter second meant for an address family that does not work
                        const remaining = (this._connectionDeadline as number) - Date.now();
                        opts.autoSelectFamilyAttemptTimeout = Math.max(Math.floor(remaining / ordered.length), 10);
                    }
                    opts.lookup = ((hostname: string, lookupOptions: LookupOptions, callback: (...args: any[]) => void) => {
                        if (lookupOptions && lookupOptions.all) {
                            const all = ordered.map(address => ({ address, family: net.isIPv6(address) ? 6 : 4 }));
                            return setImmediate(() => callback(null, all));
                        }
                        setImmediate(() => callback(null, ordered[0], net.isIPv6(ordered[0]) ? 6 : 4));
                    }) as net.LookupFunction;
                } else if (addresses.length) {
                    opts.host = addresses[0];
                }

                this._connectToHost(opts, this.secureConnection);
            });
        }
    }

    /**
     * Resolves the hostname and applies resolved values to opts,
     * then calls the provided callback with the resolved data
     *
     * @param opts Connection options (modified in place)
     * @param callback Called with resolved data on success
     * @internal
     */
    _resolveAndConnect(opts: SMTPConnectionConnectOptions, callback: (resolved: shared.ResolvedHostname) => void): void {
        return shared.resolveHostname(opts, (err, resolved) => {
            if (err) {
                return setImmediate(() => this._onError(err, 'EDNS', false, 'CONN'));
            }
            this.logger.debug(
                {
                    tnx: 'dns',
                    source: opts.host,
                    resolved: resolved!.host,
                    cached: !!resolved!.cached
                },
                'Resolved %s as %s [cache %s]',
                opts.host,
                resolved!.host,
                resolved!.cached ? 'hit' : 'miss'
            );
            for (const key of Object.keys(resolved!)) {
                if (key.charAt(0) !== '_' && (resolved as { [key: string]: any })[key]) {
                    (opts as { [key: string]: any })[key] = (resolved as { [key: string]: any })[key];
                }
            }
            callback(resolved!);
        });
    }

    /**
     * Attempts to connect to the specified host address
     *
     * @param opts Connection options
     * @param secure Whether to use TLS
     * @internal
     */
    _connectToHost(opts: SMTPConnectionConnectOptions, secure: boolean): void {
        // If the client was closed while DNS resolution was in flight, do not open
        // a socket here: close() ran with this._socket still unset and so had
        // nothing to tear down, and _onConnect's remedial close() is a no-op once
        // _closing is set, the freshly connected socket would leak.
        if (this._destroyed || this._closing) {
            return;
        }

        const connectFn: (options: SMTPConnectionConnectOptions, connectionListener: () => void) => net.Socket = secure ? tls.connect : net.connect;
        try {
            this._socket = connectFn(opts, () => this._onConnect());
            this._setupConnectionHandlers();
        } catch (E: any) {
            setImmediate(() => this._onError(E, 'ECONNECTION', false, 'CONN'));
            return;
        }
    }

    /**
     * Sets up connection timeout and error handlers
     * @internal
     */
    _setupConnectionHandlers(): void {
        this._startPhase(Math.max((this._connectionDeadline || Date.now()) - Date.now(), 0), timeoutError('Connection timeout', 'CONNECT_TIMEOUT'));

        (this._socket as net.Socket).on('error', this._onConnectionSocketError);
    }

    /**
     * Starts the timer of a connection phase: connecting, waiting for the greeting or a TLS
     * upgrade. The phases follow one another, so starting one ends the one before
     *
     * @param timeout Time the phase may take
     * @param err Error to fail with when it takes longer
     * @internal
     */
    _startPhase(timeout: number, err: NodemailerError): void {
        this._clearPhase();
        this._phaseTimer = setTimeout(() => {
            this._phaseTimer = false;
            this._onError(err, 'ETIMEDOUT', false, 'CONN');
        }, timeout);
    }

    /**
     * Time the greeting or a STARTTLS upgrade may take: greetingTimeout, cut short by what is left
     * of connectionTimeout
     *
     * @internal
     */
    _remainingSetupTime(): number {
        return Math.min(this.options.greetingTimeout || GREETING_TIMEOUT, Math.max((this._connectionDeadline || Infinity) - Date.now(), 1));
    }

    /** @internal */
    _clearPhase(): void {
        clearTimeout(this._phaseTimer as NodeJS.Timeout);
        this._phaseTimer = false;
    }

    /**
     * Sends QUIT
     */
    quit(): void {
        this._sendCommand('QUIT');
        this._responseActions.push(this.close);
    }

    /**
     * Closes the connection to the server
     */
    close(): void {
        this._clearPhase();
        this._responseActions = [];

        // allow to run this function only once
        if (this._closing) {
            return;
        }
        this._closing = true;

        // anything but a non-negative finite number keeps the default grace period
        const configuredCloseTimeout = this.options.socketCloseTimeout;
        const socketCloseTimeout =
            typeof configuredCloseTimeout === 'number' && Number.isFinite(configuredCloseTimeout) && configuredCloseTimeout >= 0
                ? configuredCloseTimeout
                : CLOSE_TIMEOUT;
        const closeMethod = this.stage === 'init' || socketCloseTimeout === 0 ? 'destroy' : 'end';

        this.logger.debug(
            {
                tnx: 'smtp'
            },
            'Closing connection to the server using "%s"',
            closeMethod
        );

        // after STARTTLS this is the TLS socket, tear that one down and not the plain socket it
        // wraps (Node 27 exposes the wrapped socket as `.socket`)
        const socket = this._socket;

        // Detach any in-flight DATA stream from the socket so the source stream
        // can be garbage-collected once the socket is gone.
        if (this._currentDataStream) {
            try {
                this._currentDataStream.unpipe(this._socket as net.Socket);
            } catch (_E) {
                // ignore
            }
            this._currentDataStream = false;
        }

        // The message stream of the transaction being attempted is released as well. An
        // already ended stream is left as it was: the end of a piped source is what lets the
        // DATA stream be flushed to the socket, and destroying it here would cut that short
        const activeTransaction = this._envelope ? (this._envelope as SMTPConnectionEnvelope).activeTransaction : false;
        if (activeTransaction && activeTransaction.messageStream && !activeTransaction.messageStream.readableEnded) {
            try {
                activeTransaction.messageStream.destroy();
            } catch (_E) {
                // ignore
            }
            activeTransaction.messageStream = false;
        }

        // Detach from the message stream as well and release whatever it reads from, the message
        // can not be sent over this connection anymore. The listener is swapped for a no-op rather
        // than removed, a stream destroyed with an error would otherwise throw it as unhandled
        if (this._pendingSend) {
            const { stream, onStreamError } = this._pendingSend;
            const current = typeof stream === 'function' ? false : (stream as Readable | false);
            if (current && typeof (current as Readable).removeListener === 'function') {
                (current as Readable).removeListener('error', onStreamError);
                (current as Readable).on('error', TEARDOWN_NOOP);
                (current as Readable).destroy();
            }
            this._pendingSend = false;
        }

        if (socket && !socket.destroyed) {
            try {
                // Clear socket timeout to prevent timer leaks
                socket.setTimeout(0);
                // Remove all listeners to allow proper garbage collection
                socket.removeListener('data', this._onSocketData);
                socket.removeListener('timeout', this._onSocketTimeout);
                socket.removeListener('close', this._onSocketClose);
                socket.removeListener('end', this._onSocketEnd);
                socket.removeListener('error', this._onSocketError);
                socket.removeListener('error', this._onConnectionSocketError);
                // Absorb errors that may fire during socket teardown (e.g. server
                // sending cleartext after TLS shutdown triggers ERR_SSL_BAD_RECORD_TYPE)
                socket.on('error', TEARDOWN_NOOP);
                socket[closeMethod]();
                if (closeMethod === 'end') {
                    // end() only closes our side, a server that never closes its own would keep
                    // the socket, and the process with it, around for good
                    const closeTimer = setTimeout(() => socket.destroy(), socketCloseTimeout);
                    if (typeof closeTimer.unref === 'function') {
                        closeTimer.unref();
                    }
                    socket.once('close', () => clearTimeout(closeTimer));
                }
            } catch (_E) {
                // just ignore
            }
        }

        this._destroy();
    }

    /**
     * Authenticate user
     */
    login(authData: SMTPConnectionAuth | undefined, callback: SMTPConnectionCallback): void {
        const isDestroyedMessage = this._isDestroyedMessage('login');
        if (isDestroyedMessage) {
            return callback(this._formatError(isDestroyedMessage, 'ECONNECTION', false, 'API'));
        }

        this._auth = authData || {};
        // Select SASL authentication method
        this._authMethod = (this._auth.method || '').toString().trim().toUpperCase() || false;

        // XOAUTH2 needs a token generator or a custom handler, without either the method
        // can not be run even when it is the only one the server advertised
        const canUseXOAuth2 = !!this._auth.oauth2 || this.customAuth.has('XOAUTH2');

        if (!this._authMethod && this._auth.oauth2 && !this._auth.credentials) {
            this._authMethod = 'XOAUTH2';
        } else if (!this._authMethod || (this._authMethod === 'XOAUTH2' && !this._auth.oauth2)) {
            // use the first supported method that can be run
            const supported = this._supportedAuth.find(method => method !== 'XOAUTH2' || canUseXOAuth2);
            this._authMethod = (supported || 'PLAIN').toUpperCase().trim();
        }

        // a token login needs no credentials, every other method and every custom handler
        // gets them filled in from the user and pass values
        if (
            (this._authMethod !== 'XOAUTH2' || this.customAuth.has('XOAUTH2')) &&
            (!this._auth.credentials || !this._auth.credentials.user || !this._auth.credentials.pass)
        ) {
            if ((this._auth.user && this._auth.pass) || this.customAuth.has(this._authMethod)) {
                this._auth.credentials = {
                    user: this._auth.user,
                    pass: this._auth.pass,
                    options: this._auth.options
                };
            } else {
                return callback(this._formatError('Missing credentials for "' + this._authMethod + '"', 'EAUTH', false, 'API'));
            }
        }

        if (this.customAuth.has(this._authMethod)) {
            const handler = this.customAuth.get(this._authMethod) as SMTPConnectionCustomAuthHandler;
            let lastResponse: string | undefined;
            let returned = false;

            const resolve = () => {
                if (returned) {
                    return;
                }
                returned = true;
                this.logger.info(
                    {
                        tnx: 'smtp',
                        username: this._auth.user,
                        action: 'authenticated',
                        method: this._authMethod
                    },
                    'User %s authenticated',
                    JSON.stringify(this._auth.user)
                );
                this.authenticated = true;
                callback(null, true);
            };

            const reject = (err: Error | string) => {
                if (returned) {
                    return;
                }
                returned = true;
                callback(this._formatError(err, 'EAUTH', lastResponse, 'AUTH ' + this._authMethod));
            };

            // one implementation serves both sendCommand overloads, the promise is returned
            // exactly when no callback was given
            const sendCommand = (cmd: string, done?: SMTPConnectionCustomAuthCommandCallback): Promise<SMTPConnectionCustomAuthResponse> | undefined => {
                let promise: Promise<SMTPConnectionCustomAuthResponse> | undefined;

                if (!done) {
                    promise = new Promise((resolve, reject) => {
                        done = shared.callbackPromise(resolve, reject);
                    });
                }

                this._responseActions.push(str => {
                    lastResponse = str;

                    let codes = str.match(/^(\d+)(?:\s(\d+\.\d+\.\d+))?\s/);
                    let data = {
                        command: cmd,
                        response: str
                    } as SMTPConnectionCustomAuthResponse;
                    if (codes) {
                        data.status = Number(codes[1]) || 0;
                        if (codes[2]) {
                            data.code = codes[2];
                        }
                        data.text = str.substr(codes[0].length);
                    } else {
                        data.text = str;
                        data.status = 0; // just in case we need to perform numeric comparisons
                    }
                    (done as SMTPConnectionCustomAuthCommandCallback)(null, data);
                });
                setImmediate(() => this._sendCommand(cmd, maskAuthCommand(cmd)));

                return promise;
            };

            const handlerResponse = handler({
                auth: this._auth as SMTPConnectionCustomAuthData,
                method: this._authMethod,

                extensions: ([] as string[]).concat(this._supportedExtensions),
                authMethods: ([] as string[]).concat(this._supportedAuth),
                maxAllowedSize: this._maxAllowedSize || false,

                sendCommand: sendCommand as SMTPConnectionCustomAuthContext['sendCommand'],

                resolve,
                reject
            }) as Promise<unknown> | undefined;

            if (handlerResponse && typeof handlerResponse.catch === 'function') {
                // a promise was returned
                handlerResponse.then(resolve).catch(reject);
            }

            return;
        }

        switch (this._authMethod) {
            case 'XOAUTH2':
                this._handleXOauth2Token(false, callback);
                return;
            case 'LOGIN':
                this._responseActions.push(str => {
                    this._actionAUTH_LOGIN_USER(str, callback);
                });
                this._sendCommand('AUTH LOGIN');
                return;
            case 'PLAIN':
                this._responseActions.push(str => {
                    this._actionAUTHComplete(str, callback);
                });
                this._sendCommand(
                    'AUTH PLAIN ' +
                        Buffer.from(
                            //this._auth.user+'\u0000'+
                            '\u0000' + // skip authorization identity as it causes problems with some servers
                                (this._auth.credentials as SMTPConnectionCredentials).user +
                                '\u0000' +
                                (this._auth.credentials as SMTPConnectionCredentials).pass,
                            'utf-8'
                        ).toString('base64'),
                    // log entry without passwords
                    'AUTH PLAIN ' +
                        Buffer.from(
                            //this._auth.user+'\u0000'+
                            '\u0000' + // skip authorization identity as it causes problems with some servers
                                (this._auth.credentials as SMTPConnectionCredentials).user +
                                '\u0000' +
                                '/* secret */',
                            'utf-8'
                        ).toString('base64')
                );
                return;
            case 'CRAM-MD5':
                this._responseActions.push(str => {
                    this._actionAUTH_CRAM_MD5(str, callback);
                });
                this._sendCommand('AUTH CRAM-MD5');
                return;
        }

        return callback(this._formatError('Unknown authentication method "' + this._authMethod + '"', 'EAUTH', false, 'API'));
    }

    /**
     * Sends a message
     *
     * @param envelope Envelope object, {from: addr, to: [addr]}. A recipient may be an
     *        {address, dsn} object, see SMTPEnvelopeAddress. Recipients whose effective RET
     *        differs are delivered in separate SMTP transactions
     * @param message String, Buffer or a Stream, or a function returning a fresh message stream
     *        for each SMTP transaction (needed when the recipients split into several)
     * @param done Callback to return once sending is completed
     */
    send(envelope: SMTPEnvelope, message: string | Buffer | Readable | (() => Readable), done: SMTPConnectionSendCallback): void {
        // ensure that the callback is only called once. The public callback type has a
        // required result, the error paths hand over the error alone
        let returned = false;
        const callback: ResultCallback<SMTPConnectionSendInfo> = (err, info) => {
            if (returned) {
                return;
            }
            returned = true;
            if (this._pendingSend && this._pendingSend.callback === callback) {
                this._pendingSend = false;
            }

            (done as ResultCallback<SMTPConnectionSendInfo>)(err, info);
        };

        if (!message) {
            return callback(this._formatError('Empty message', 'EMESSAGE', false, 'API'));
        }

        const isDestroyedMessage = this._isDestroyedMessage('send message');
        if (isDestroyedMessage) {
            return callback(this._formatError(isDestroyedMessage, 'ECONNECTION', false, 'API'));
        }

        // reject larger messages than allowed
        if (this._maxAllowedSize && (envelope.size as number) > this._maxAllowedSize) {
            setImmediate(() => {
                callback(this._formatError('Message size larger than allowed ' + this._maxAllowedSize, 'EMESSAGE', false, 'MAIL FROM'));
            });
            return;
        }

        const messageStream = typeof message === 'function' ? false : (message as Readable | Buffer | string);
        const pendingSend: SMTPConnectionPendingSend = {
            callback,
            stream: message as Readable | Buffer | string | (() => Readable),
            onStreamError: err => callback(this._formatError(err, 'ESTREAM', false, 'API'))
        };
        if (messageStream && typeof (messageStream as Readable).on === 'function') {
            pendingSend.stream = messageStream as Readable;
            (messageStream as Readable).on('error', pendingSend.onStreamError);
        }
        this._pendingSend = pendingSend;

        // _setEnvelope runs every transaction the recipients need and calls back once with the
        // final result, or with an error that carries the per-transaction bookkeeping
        this._setEnvelope(envelope, (err, info) => {
            if (err) {
                // the message is not going to be sent, release whatever the stream reads from
                const current = this._pendingSend ? this._pendingSend.stream : false;
                if (current && typeof (current as Readable).destroy === 'function') {
                    (current as Readable).destroy();
                } else if (messageStream && typeof (messageStream as Readable).destroy === 'function') {
                    (messageStream as Readable).destroy();
                }
                this._clearSendState();

                return callback(err);
            }

            return callback(null, info as SMTPConnectionSendInfo);
        });
    }

    /**
     * Resets connection state
     *
     * @param callback Callback to return once connection is reset
     */
    reset(callback: SMTPConnectionCallback): void {
        const isDestroyedMessage = this._isDestroyedMessage('reset');
        if (isDestroyedMessage) {
            return callback(this._formatError(isDestroyedMessage, 'ECONNECTION', false, 'API'));
        }

        this._sendCommand('RSET');
        this._responseActions.push(str => {
            if (str.charAt(0) !== '2') {
                return callback(this._formatError('Could not reset session state. response=' + str, 'EPROTOCOL', str, 'RSET'));
            }
            this._envelope = false;
            return callback(null, true);
        });
    }

    /**
     * Connection listener that is run when the connection to
     * the server is opened
     *
     * @event
     * @internal
     */
    _onConnect(): void {
        const socket = this._socket as net.Socket;
        this._clearPhase();

        this.logger.info(
            {
                tnx: 'network',
                localAddress: socket.localAddress,
                localPort: socket.localPort,
                remoteAddress: socket.remoteAddress,
                remotePort: socket.remotePort
            },
            '%s established to %s:%s',
            this.secure ? 'Secure connection' : 'Connection',
            socket.remoteAddress,
            socket.remotePort
        );

        if (this._destroyed) {
            // Connection was established after we already had canceled it
            this.close();
            return;
        }

        this.stage = 'connected';

        // clear existing listeners for the socket
        socket.removeListener('data', this._onSocketData);
        socket.removeListener('timeout', this._onSocketTimeout);
        socket.removeListener('close', this._onSocketClose);
        socket.removeListener('end', this._onSocketEnd);
        // Switch from connection-phase error handler to normal error handler
        socket.removeListener('error', this._onConnectionSocketError);
        // _upgradeConnection (options.connection + secure) may already have attached
        // the normal handler; remove it first so we never end up with a duplicate
        socket.removeListener('error', this._onSocketError);

        socket.on('error', this._onSocketError);
        socket.on('data', this._onSocketData);
        socket.once('close', this._onSocketClose);
        socket.once('end', this._onSocketEnd);

        socket.setTimeout(this.options.socketTimeout || SOCKET_TIMEOUT);
        socket.on('timeout', this._onSocketTimeout);

        // keepalive also covers sockets handed over by a proxy or by the caller
        if (typeof socket.setKeepAlive === 'function') {
            socket.setKeepAlive(true, KEEPALIVE_DELAY);
        }
        // Commands are written in the batches they belong to (see cork() for PIPELINING), Nagle
        // would only hold a write back until the server acknowledged the previous one. Against a
        // server that delays its ACKs that costs 40ms on every message
        if (typeof socket.setNoDelay === 'function') {
            socket.setNoDelay(true);
        }

        // bounded by greetingTimeout and by what is left of connectionTimeout, which covers setting
        // the session up from the DNS lookup to the end of a STARTTLS upgrade
        this._startPhase(this._remainingSetupTime(), timeoutError('Greeting never received', 'GREETING_TIMEOUT'));

        this._responseActions.push(this._actionGreeting);

        // we have a 'data' listener set up so resume socket if it was paused
        socket.resume();
    }

    /**
     * Ends the session after a 421 reply. The replies queued for commands sent along with the
     * answered one are not going to come, so the message in flight is failed here
     *
     * @param str The 421 reply
     * @internal
     */
    _onServerClosing(str: string): void {
        if (this._destroyed) {
            return;
        }
        const pendingSend = this._pendingSend;
        const envelope = this._envelope as SMTPConnectionEnvelope | false;
        this._responseActions = [];
        this.close();
        if (pendingSend) {
            // whatever was accepted before this point stays accepted; the rest is never attempted
            const err = this._buildSendError((envelope && envelope.mailError) || this._formatError('Server closed the connection', 'ECONNECTION', str, 'CONN'));
            this._clearSendState();
            pendingSend.callback(err);
        }
    }

    /**
     * Puts the bookkeeping of a failed send onto the error, so the caller sees per-recipient and
     * per-transaction states even when the message as a whole failed
     *
     * @param err The error that ended the send
     * @returns The same error, with the bookkeeping attached
     * @internal
     */
    _buildSendError(err: NodemailerError): NodemailerError {
        const envelope = this._envelope as SMTPConnectionEnvelope | false;
        if (!envelope) {
            return err;
        }
        if (envelope.transactions) {
            err.transactions = envelope.transactions.map(transaction => transaction.result);
        }
        if (envelope.recipientResults) {
            err.recipients = envelope.recipientResults;
            err.rejected = envelope.recipientResults.filter(recipient => recipient.status === 'rejected').map(recipient => recipient.address);
            err.rejectedErrors = envelope.recipientResults
                .filter(recipient => recipient.status === 'rejected' && recipient.error)
                .map(recipient => recipient.error as NodemailerError);
        }
        if (envelope.dsnSkipped?.length) {
            err.dsn = envelope.dsnSkipped;
        }
        return err;
    }

    /**
     * 'data' listener for data coming from the server
     *
     * @event
     * @param chunk Data chunk coming from the server
     * @internal
     */
    _onData(chunk: Buffer): void {
        if (this._destroyed || !chunk || !chunk.length) {
            return;
        }

        const maxResponseSize = this.options.maxResponseSize || MAX_RESPONSE_SIZE;
        const data = chunk.toString('binary');

        // A chunk without a line break only extends the line currently being received, so
        // keep it in the remainder and leave that string unflattened. Splitting the whole
        // remainder again on every chunk would rescan everything buffered for that line so
        // far, which is quadratic in the length of a line the peer never terminates
        if (!data.includes('\n')) {
            this._remainder += data;
            if (this._remainder.length > maxResponseSize) {
                return this._onResponseTooLarge();
            }
            return;
        }

        const lines = (this._remainder + data).split(/\r?\n/);

        this._remainder = lines.pop() as string;

        for (let i = 0, len = lines.length; i < len; i++) {
            if (this._responsePartial) {
                this._responseQueue[this._responseQueue.length - 1] += '\n' + lines[i];
            } else {
                this._responseQueue.push(lines[i]);
            }

            // The line just added is the last line of that queue entry, so it alone decides
            // whether the reply is still partial. Looking for the last line of the accumulated
            // entry instead would rescan a string that grows with every continuation line,
            // which is quadratic in the size of the reply
            this._responsePartial = isPartialLine(lines[i]);

            // Checked as each line lands, so a peer that never completes a reply cannot keep
            // buffering, and the limit does not depend on how it split its bytes into chunks
            if (this._responsePartial && this._responseQueue[this._responseQueue.length - 1].length > maxResponseSize) {
                return this._onResponseTooLarge();
            }
        }

        if (this._remainder.length > maxResponseSize) {
            return this._onResponseTooLarge();
        }

        if (this._responsePartial) {
            return;
        }

        this._processResponse();
    }

    /**
     * Drops a connection whose peer keeps extending a reply it never completes, releasing
     * whatever was buffered for that reply
     * @internal
     */
    _onResponseTooLarge(): void {
        this._remainder = '';
        this._responseQueue = [];
        this._responsePartial = false;
        this._onError(new Error('Server response exceeds maximum allowed size'), 'EPROTOCOL', false, 'CONN');
    }

    /**
     * 'error' listener for the socket
     *
     * @event
     * @param err Error object
     * @param type Error name
     * @param data Server response that triggered the error, false if there is none
     * @param command SMTP command that was in flight
     * @internal
     */
    _onError(err: NodemailerError | string, type: string | false, data: string | false, command: string | false): void {
        this._clearPhase();

        if (this._destroyed) {
            // just ignore, already closed
            // this might happen when a socket is canceled because of reached timeout
            // but the socket timeout error itself receives only after
            return;
        }

        err = this._formatError(err, type, data, command);

        // the message carries the server response, it is an argument and not the format string
        if (isTransientError(err)) {
            this.logger.warn({ tnx: 'smtp', err }, '%s', err.message);
        } else {
            this.logger.error({ tnx: 'smtp', err }, '%s', err.message);
        }

        // close() forgets the send in flight, it is completed with this same error afterwards so
        // a late message stream error has nothing left to report
        const pendingSend = this._pendingSend;

        this.emit('error', err);
        this.close();
        if (pendingSend) {
            const sendError = this._buildSendError(err);
            this._clearSendState();
            pendingSend.callback(sendError);
        }
    }

    /** @internal */
    _formatError(message: Error | string, type?: string | false, response?: string | false, command?: string | false): NodemailerError {
        let err: NodemailerError;

        if (/Error\]$/i.test(Object.prototype.toString.call(message))) {
            err = message as NodemailerError;
        } else {
            err = new Error(message as string);
        }

        // a permission model denial keeps its own code, see ERR_ACCESS_DENIED
        if (type && type !== 'Error' && err.code !== ERR_ACCESS_DENIED) {
            // the code of a system error, such as ECONNREFUSED, still tells what happened
            if (err.code && err.code !== type && !err.originalCode) {
                err.originalCode = err.code;
            }
            err.code = type;
        }

        if (response) {
            err.response = response;
            err.message += ': ' + response;
        }

        const responseCode = (typeof response === 'string' && Number((response.match(/^\d+/) || [])[0])) || false;
        if (responseCode) {
            err.responseCode = responseCode;
            err.permanent = isPermanentResponseCode(responseCode);
        }

        if (command) {
            err.command = command;
        }

        return err;
    }

    /**
     * 'close' listener for the socket
     *
     * @event
     * @internal
     */
    _onClose(): void {
        let serverResponse: string | false = false;

        if (this._remainder && this._remainder.trim()) {
            this.lastServerResponse = serverResponse = decodeServerResponse(this._remainder.trim());
            if (this.options.debug || this.options.transactionLog) {
                this.logger.debug(
                    {
                        tnx: 'server'
                    },
                    serverResponse
                );
            }
        }

        this.logger.info(
            {
                tnx: 'network'
            },
            'Connection closed'
        );

        // the unterminated remainder is only reported as a reply (and so gives the error a responseCode)
        // when it starts like a complete failure reply, not for a fragment such as "55" or a 250
        const failureResponse = typeof serverResponse === 'string' && /^[45]\d{2}[ -]/.test(serverResponse) ? serverResponse : false;

        if (this.upgrading && !this._destroyed) {
            return this._onError(new Error('Connection closed unexpectedly'), 'ETLS', failureResponse, 'CONN');
        }

        if (!failureResponse && this._responseActions[0] === this._actionGreeting && this._connectCallback && !this._destroyed) {
            // A silent close before the greeting is handed to the connect() callback rather than
            // emitted as 'error', callers that never saw an error for it must not start throwing one
            const connectCallback = this._connectCallback;
            this._connectCallback = false;
            const err = this._formatError(new Error('Connection closed unexpectedly'), 'ECONNECTION', false, 'CONN');
            this.logger.warn({ tnx: 'network' }, err.message);
            connectCallback(err);
            this.close();
            return;
        }

        if (!failureResponse && this.stage === 'connected' && !this._responseActions.length && !this._pendingSend && !this._destroyed && !this._closing) {
            // nothing was waiting for the server, so this is the server ending an idle session
            // (usually after its idle timeout), not a failure
            this.logger.info(
                {
                    tnx: 'network'
                },
                'Server closed the idle connection'
            );
            return this._destroy();
        }

        if (failureResponse || (this._responseActions[0] !== this.close && !this._destroyed)) {
            return this._onError(new Error('Connection closed unexpectedly'), 'ECONNECTION', failureResponse, 'CONN');
        }

        this._destroy();
    }

    /**
     * 'end' listener for the socket
     *
     * @event
     * @internal
     */
    _onEnd(): void {
        if (this._socket && !this._socket.destroyed) {
            // Peer sent FIN, finish our half of the close gracefully rather
            // than destroying. 'close' fires after the OS finalizes teardown.
            this._socket.end();
        }
    }

    /**
     * 'timeout' listener for the socket
     *
     * @event
     * @internal
     */
    _onTimeout(): void {
        return this._onError(timeoutError('Timeout', 'SOCKET_TIMEOUT'), 'ETIMEDOUT', false, 'CONN');
    }

    /**
     * Destroys the client, emits 'end'
     * @internal
     */
    _destroy(): void {
        if (this._destroyed) {
            return;
        }
        this._destroyed = true;
        // keep the documented public flag in sync with the private state
        this.destroyed = true;
        // a connection the server dropped before the greeting would otherwise keep
        // the greeting timer, and with it the process, alive until it fires
        this._clearPhase();
        this.emit('end');
    }

    /**
     * Upgrades the connection to TLS
     *
     * @param callback Callback function to run when the connection
     *        has been secured
     * @internal
     */
    _upgradeConnection(callback: (err: Error | null, secured?: boolean) => void): void {
        if (this._destroyed || this._closing) {
            return;
        }
        // RFC 3207 section 6: the client MUST discard any knowledge obtained from
        // the server that was not received over the TLS-protected session. Drop any
        // buffered input received before the handshake so a man-in-the-middle cannot
        // inject plaintext bytes after the "220" reply (e.g. a CRLF-free fragment that
        // would otherwise be prepended to the first post-TLS response and parsed as
        // part of the secured EHLO capabilities). STARTTLS response injection.
        const discarded = this._remainder.length + this._responseQueue.reduce((total, response) => total + response.length, 0);
        if (discarded) {
            // a server does not send anything here on its own, this is worth knowing about
            this.logger.warn(
                {
                    tnx: 'smtp',
                    discarded
                },
                'Discarded %s bytes received in plaintext after the STARTTLS response',
                discarded
            );
        }
        this._plaintextEhlo = false;
        this._remainder = '';
        this._responseQueue = [];
        this._responsePartial = false;

        // do not remove all listeners or it breaks node v0.10 as there's
        // apparently a 'finish' event set that would be cleared as well

        // we can safely keep 'error', 'end', 'close' etc. events
        const socketPlain = this._socket as net.Socket;
        socketPlain.removeListener('data', this._onSocketData); // incoming data is going to be gibberish from this point onwards
        socketPlain.removeListener('timeout', this._onSocketTimeout); // timeout will be re-set for the new socket object
        socketPlain.setTimeout(0);

        const opts: tls.ConnectionOptions = Object.assign(
            {
                socket: socketPlain,
                host: this.host
            },
            this.options.tls || {}
        );

        // ensure servername for SNI
        if (this.servername && !opts.servername) {
            opts.servername = this.servername;
        }

        // Remove all listeners from the plain socket to allow proper garbage
        // collection. Used on both the TLS-success path and the synchronous
        // tls.connect() throw path; either way the plain socket is done.
        const removePlainSocketListeners = () => {
            socketPlain.removeListener('close', this._onSocketClose);
            socketPlain.removeListener('end', this._onSocketEnd);
            socketPlain.removeListener('error', this._onSocketError);
            // the connection-phase handler is attached when upgrading a pre-opened
            // options.connection socket; strip it so nothing lingers on the plain socket
            socketPlain.removeListener('error', this._onConnectionSocketError);
        };

        this.upgrading = true;

        // the socket timeout only notices a server that sends nothing at all, a handshake that
        // trickles along would otherwise hold the connection for as long as the server likes
        // STARTTLS is the last step of setting the session up
        this._startPhase(this._remainingSetupTime(), timeoutError('TLS handshake timed out', 'UPGRADE_TIMEOUT'));

        // tls.connect is not an asynchronous function however it may still throw errors and requires to be wrapped with try/catch
        try {
            this._socket = tls.connect(opts, () => {
                this._clearPhase();
                this.secure = true;
                this.upgrading = false;
                (this._socket as net.Socket).on('data', this._onSocketData);

                removePlainSocketListeners();

                return callback(null, true);
            });
        } catch (err: any) {
            this._clearPhase();
            removePlainSocketListeners();
            return callback(err);
        }

        this._socket.on('error', this._onSocketError);
        this._socket.once('close', this._onSocketClose);
        this._socket.once('end', this._onSocketEnd);

        this._socket.setTimeout(this.options.socketTimeout || SOCKET_TIMEOUT); // 10 min.
        this._socket.on('timeout', this._onSocketTimeout);

        // resume in case the socket was paused
        socketPlain.resume();
    }

    /**
     * Processes queued responses from the server
     * @internal
     */
    _processResponse(): boolean | void {
        if (!this._responseQueue.length) {
            return false;
        }

        const raw = (this._responseQueue.shift() || '').toString();

        // Skip unexpected empty lines without consuming a response action or
        // overwriting lastServerResponse; reprocess whatever else is queued.
        if (!raw.trim()) {
            setImmediate(() => this._processResponse());
            return;
        }

        if (isPartialResponse(raw)) {
            // the rest of the reply is still on its way: put it back on the queue and wait
            // rather than dropping it. It has not been received in full, so it must not be
            // reported as the last server response either
            this._responseQueue.unshift(raw);
            return;
        }

        const str = (this.lastServerResponse = decodeServerResponse(raw));

        if (this.options.debug || this.options.transactionLog) {
            this.logger.debug(
                {
                    tnx: 'server'
                },
                str.replace(/\r?\n$/, '')
            );
        }

        const action = this._responseActions.shift();
        // RFC 5321 4.2: 421 means the server is about to close the connection, whatever it answers
        const closing = /^421[ -]/.test(str);

        if (typeof action === 'function') {
            // the command gets its own error first, the code tells which step failed
            action.call(this, str);
            if (closing) {
                return this._onServerClosing(str);
            }
            setImmediate(() => this._processResponse());
        } else if (closing && !this._pendingSend && this.stage === 'connected') {
            // RFC 5321 4.2: a server may send 421 at any time when it is about to close the
            // connection. Nothing was waiting for a reply, so this ends an idle session
            this.logger.info(
                {
                    tnx: 'smtp'
                },
                'Server closed the idle connection: %s',
                str
            );
            this.close();
        } else {
            return this._onError(new Error('Unexpected Response'), 'EPROTOCOL', str, 'CONN');
        }
    }

    /**
     * Send a command to the server, append \r\n
     *
     * @param str String to be sent to the server
     * @param logStr Optional string to be used for logging instead of the actual string
     * @internal
     */
    _sendCommand(str: string, logStr?: string): void {
        if (this._destroyed) {
            // Connection already closed, can't send any more data
            return;
        }

        const socket = this._socket as net.Socket;
        if (socket.destroyed) {
            return this.close();
        }

        if (this.options.debug || this.options.transactionLog) {
            this.logger.debug(
                {
                    tnx: 'client'
                },
                (logStr || str || '').toString().replace(/\r?\n$/, '')
            );
        }

        socket.write(Buffer.from(str + '\r\n', 'utf-8'));
    }

    /**
     * Initiates a new message by submitting envelope data, starting with
     * MAIL FROM: command
     *
     * @param envelope Envelope object in the form of
     *        {from:'...', to:['...']}
     *        or
     *        {from:{address:'...',name:'...'}, to:[address:'...',name:'...']}
     * @param callback Callback to run once the envelope is processed
     * @internal
     */
    _setEnvelope(envelope: SMTPEnvelope | undefined, callback: SMTPConnectionEnvelopeCallback): void {
        let useSmtpUtf8 = false;
        this._envelopeCallback = callback;

        this._envelope = (envelope || {}) as SMTPConnectionEnvelope;
        this._envelope.from = ((this._envelope.from && (this._envelope.from as SMTPEnvelopeAddress).address) || this._envelope.from || '').toString().trim();

        // Recipient addresses and their own DSN values are read before `to` is replaced by the
        // plain address list. Everything DSN related stays in the SMTP envelope, it is never
        // written into a To, Cc or Bcc header
        const recipientSource = (this._envelope.recipients as SMTPEnvelope['to']) || (this._envelope.to as SMTPEnvelope['to']);
        const recipientInputs = ([] as Array<string | SMTPEnvelopeAddress>).concat(recipientSource || []);
        const recipientAddresses = recipientInputs.map(to => ((to && (to as SMTPEnvelopeAddress).address) || to || '').toString().trim());
        this._envelope.to = recipientAddresses;

        if (!this._envelope.to.length) {
            return callback(this._formatError('No recipients defined', 'EENVELOPE', false, 'API'));
        }

        if (this._envelope.from && /[\r\n<>]/.test(this._envelope.from)) {
            return callback(this._formatError('Invalid sender ' + JSON.stringify(this._envelope.from), 'EENVELOPE', false, 'API'));
        }

        // check if the sender address uses only ASCII characters,
        // otherwise require usage of SMTPUTF8 extension
        if (/[\x80-\uFFFF]/.test(this._envelope.from)) {
            useSmtpUtf8 = true;
        }

        for (let i = 0, len = this._envelope.to.length; i < len; i++) {
            if (!this._envelope.to[i] || /[\r\n<>]/.test(this._envelope.to[i])) {
                return callback(this._formatError('Invalid recipient ' + JSON.stringify(this._envelope.to[i]), 'EENVELOPE', false, 'API'));
            }

            // check if the recipients addresses use only ASCII characters,
            // otherwise require usage of SMTPUTF8 extension
            if (/[\x80-\uFFFF]/.test(this._envelope.to[i])) {
                useSmtpUtf8 = true;
            }
        }

        // the envelope level DSN is validated once and is the fallback of every recipient
        let envelopeDsn: SMTPEnvelopeDsn | null = null;
        if (this._envelope.dsn) {
            try {
                envelopeDsn = this._setDsnEnvelope(this._envelope.dsn);
            } catch (err: any) {
                return callback(this._formatError('Invalid DSN ' + err.message, 'EENVELOPE', false, 'API'));
            }
            this._envelope.dsn = envelopeDsn;
        }

        // Every recipient gets an effective DSN: the fields it does not set itself are
        // inherited from the envelope level DSN
        const recipientDsns: SMTPConnectionRecipientDsn[] = [];
        for (let i = 0; i < recipientInputs.length; i++) {
            const input = recipientInputs[i];
            const ownDsn = input && typeof input === 'object' ? (input as SMTPEnvelopeAddress).dsn : undefined;
            try {
                recipientDsns.push({
                    dsn: this._mergeRecipientDsn(envelopeDsn, ownDsn || {}),
                    ownDsn: ownDsn ? this._setDsnEnvelope(ownDsn) : null
                });
            } catch (err: any) {
                const target = ownDsn ? 'Invalid DSN for ' + JSON.stringify(recipientAddresses[i]) + ': ' : 'Invalid DSN ';
                return callback(this._formatError(target + err.message, 'EENVELOPE', false, 'API'));
            }
        }

        this._envelope.rcptQueue = [];
        this._envelope.rejected = [];
        this._envelope.rejectedErrors = [];
        this._envelope.accepted = [];
        this._envelope.dsnSupported = this._supportedExtensions.includes('DSN');

        // plan the transactions, one per distinct effective RET
        this._envelope.transactions = this._planTransactions(recipientAddresses, recipientDsns);

        // RFC 8689: validate REQUIRETLS eligibility before queuing the MAIL FROM
        // response action, so a rejection here cannot leave an orphaned action in
        // _responseActions (which would consume the next reply and desync a reused
        // connection).
        if (this._envelope.requireTLSExtensionEnabled) {
            if (!this.secure) {
                return callback(this._formatError('REQUIRETLS can only be used over TLS connections (RFC 8689)', 'EREQUIRETLS', false, 'MAIL FROM'));
            }
            if (!this._supportedExtensions.includes('REQUIRETLS')) {
                return callback(this._formatError('Server does not support REQUIRETLS extension (RFC 8689)', 'EREQUIRETLS', false, 'MAIL FROM'));
            }
        }

        // RFC 2920: with PIPELINING the whole envelope and DATA go out without waiting for the
        // replies in between, which saves two round trips for every message
        this._envelope.pipelined = this._supportedExtensions.includes('PIPELINING');

        this._envelope.activeTransaction = false;
        this._usingSmtpUtf8 = false;
        this._using8BitMime = false;
        this._envelopeStartedAt = Date.now();
        this._envelopeUseSmtpUtf8 = useSmtpUtf8;

        this._beginTransaction(0);
    }

    /**
     * Splits the recipients into the SMTP transactions they have to be delivered in: one per
     * distinct effective RET value, in the order of first appearance. A recipient without a
     * DSN, and a server without DSN support, produce a single transaction without RET
     *
     * @param addresses Recipient addresses in envelope order
     * @param dsns Effective DSN settings per recipient
     * @returns The transactions to attempt
     * @internal
     */
    _planTransactions(addresses: string[], dsns: SMTPConnectionRecipientDsn[]): SMTPConnectionPlannedTransaction[] {
        const transactions: SMTPConnectionPlannedTransaction[] = [];
        const byRet = new Map<string, SMTPConnectionPlannedTransaction>();
        const envelope = this._envelope as SMTPConnectionEnvelope;

        envelope.recipientResults = [];
        envelope.dsnSkipped = [];

        // A server without DSN support is sent the message without any DSN parameters, and
        // every option that was asked for is reported back as unused: the envelope level ones
        // once, each recipient's own ones with that recipient
        if (!envelope.dsnSupported) {
            const envelopeOptions = envelope.dsn ? this._dsnOptionNames(envelope.dsn) : [];
            if (envelopeOptions.length) {
                envelope.dsnSkipped.push({
                    scope: 'envelope',
                    reason: 'unsupported',
                    options: envelopeOptions
                });
            }
        }

        for (let i = 0; i < addresses.length; i++) {
            const { dsn, ownDsn } = dsns[i];
            const result: SMTPConnectionRecipientResult = {
                address: addresses[i],
                transaction: 0,
                index: i,
                status: 'pending'
            };
            envelope.recipientResults.push(result);

            if (!envelope.dsnSupported && ownDsn) {
                const options = this._dsnOptionNames(ownDsn);
                if (options.length) {
                    envelope.dsnSkipped.push({
                        scope: 'recipient',
                        recipient: addresses[i],
                        reason: 'unsupported',
                        options
                    });
                }
            }

            const ret = (envelope.dsnSupported ? dsn?.ret : null) || null;
            const key = ret === null ? '' : ret;
            let transaction = byRet.get(key);
            if (!transaction) {
                transaction = {
                    ret,
                    // ENVID names the message, not the recipient: it is the envelope level value
                    envid: envelope.dsnSupported ? ((envelope.dsn as SMTPEnvelopeDsn | undefined)?.envid ?? null) : null,
                    recipients: [],
                    result: {
                        ret,
                        status: 'pending',
                        recipients: []
                    }
                };
                byRet.set(key, transaction);
                transactions.push(transaction);
            }
            const plannedRecipient: SMTPConnectionPlannedRecipient = {
                address: addresses[i],
                dsn,
                index: i,
                result
            };
            transaction.recipients.push(plannedRecipient);
            transaction.result.recipients.push(addresses[i]);
            result.transaction = transactions.indexOf(transaction);
        }

        return transactions;
    }

    /**
     * The DSN option names set in a value, for the report of options the server could not take
     *
     * @param dsn DSN settings
     * @returns Names such as 'RET=FULL' or 'NOTIFY=SUCCESS'
     * @internal
     */
    _dsnOptionNames(dsn: SMTPEnvelopeDsn): string[] {
        const names: string[] = [];
        if (dsn.ret) {
            names.push('RET=' + dsn.ret);
        }
        if (dsn.notify) {
            names.push('NOTIFY=' + dsn.notify);
        }
        if (dsn.orcpt) {
            names.push('ORCPT=' + dsn.orcpt);
        }
        if (dsn.envid) {
            names.push('ENVID=' + dsn.envid);
        }
        return names;
    }

    /**
     * Merges a recipient's own DSN settings over the envelope level ones, validating the
     * fields the recipient sets. An unset field inherits the envelope value
     *
     * @param base Envelope level DSN, may be null
     * @param own The recipient's own DSN settings
     * @returns The effective DSN of the recipient
     * @internal
     */
    _mergeRecipientDsn(base: SMTPEnvelopeDsn | null, own: SMTPEnvelopeDsn): SMTPEnvelopeDsn {
        const raw: SMTPEnvelopeDsn = Object.assign({}, base || {});
        const defined = (key: keyof SMTPEnvelopeDsn) => own[key] !== undefined && own[key] !== null;
        if (defined('ret') || defined('return')) {
            raw.ret = own.ret;
            raw.return = own.return;
        }
        if (defined('envid') || defined('id')) {
            raw.envid = own.envid;
            raw.id = own.id;
        }
        if (defined('notify')) {
            raw.notify = own.notify;
        }
        if (defined('recipient') || defined('orcpt')) {
            raw.recipient = own.recipient;
            raw.orcpt = own.orcpt;
        }
        return this._setDsnEnvelope(raw);
    }

    /**
     * Opens the transaction at the given position: sends MAIL FROM, then either waits for its
     * reply before sending the RCPT TO commands one by one, or with PIPELINING sends every
     * RCPT TO and DATA at once
     *
     * @param index Position of the transaction in the planned list
     * @internal
     */
    _beginTransaction(index: number): void {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        const transactions = envelope.transactions || [];
        if (index >= transactions.length) {
            return this._finishSend();
        }
        // a connection that was closed or destroyed meanwhile can not carry more transactions
        if (this._destroyed || this._closing) {
            return;
        }

        const plan = transactions[index];
        const active: SMTPConnectionActiveTransaction = {
            plan,
            pipelined: !!envelope.pipelined,
            rcptQueue: plan.recipients.slice(),
            recipientQueue: [],
            accepted: [],
            rejected: [],
            rejectedErrors: []
        };
        envelope.activeTransaction = active;
        envelope.accepted = [];
        envelope.rejected = [];
        envelope.rejectedErrors = [];
        envelope.rcptQueue = active.rcptQueue.map(recipient => recipient.address);
        envelope.mailError = undefined;

        const args: string[] = [];
        // If the server supports SMTPUTF8 and the envelope includes an internationalized
        // email address then append SMTPUTF8 keyword to the MAIL FROM command
        if (this._envelopeUseSmtpUtf8 && this._supportedExtensions.includes('SMTPUTF8')) {
            args.push('SMTPUTF8');
            this._usingSmtpUtf8 = true;
        }
        // If the server supports 8BITMIME and the message might contain non-ascii bytes
        // then append the 8BITMIME keyword to the MAIL FROM command
        if (envelope.use8BitMime && this._supportedExtensions.includes('8BITMIME')) {
            args.push('BODY=8BITMIME');
            this._using8BitMime = true;
        }
        if (envelope.size && this._supportedExtensions.includes('SIZE')) {
            const sizeValue = Number(envelope.size) || 0;
            if (sizeValue > 0) {
                args.push('SIZE=' + sizeValue);
            }
        }

        // RET belongs to MAIL FROM and decides which transaction a recipient is in. ENVID
        // belongs to the message and is sent with every one of its transactions
        if (envelope.dsnSupported && plan.ret) {
            args.push('RET=' + shared.encodeXText(plan.ret));
        }
        if (envelope.dsnSupported && plan.envid) {
            args.push('ENVID=' + shared.encodeXText(plan.envid));
        }

        // RFC 8689: append the REQUIRETLS keyword to MAIL FROM. Eligibility
        // (TLS connection + server support) was already validated above, before
        // the response action was queued.
        if (envelope.requireTLSExtensionEnabled) {
            args.push('REQUIRETLS');
        }

        const mailFrom = 'MAIL FROM:<' + envelope.from + '>' + (args.length ? ' ' + args.join(' ') : '');
        active.lastReply = mailFrom;

        this._responseActions.push(str => this._actionMAIL(str, active));

        if (!active.pipelined) {
            this._sendCommand(mailFrom);
            return;
        }

        // corked, so the batch leaves in one segment instead of the first command alone
        const socket = this._socket as net.Socket;
        socket.cork();
        this._sendCommand(mailFrom);
        while (active.rcptQueue.length) {
            this._sendRcpt(active.rcptQueue.shift() as SMTPConnectionPlannedRecipient, active);
        }
        this._responseActions.push(str => this._actionDATA(str, active));
        this._sendCommand('DATA');
        socket.uncork();
    }

    /**
     * Ends the current transaction with the given state and moves on to the next one. An
     * already accepted transaction is never re-sent: the next transaction starts only once
     * the DATA of the current one is fully answered
     *
     * @param active The transaction that ended
     * @param status State it reached
     * @param err Error that ended it, when there was one
     * @param response Server reply that decided its state
     * @internal
     */
    _completeTransaction(active: SMTPConnectionActiveTransaction, status: 'rejected' | 'failed' | 'accepted', err?: NodemailerError, response?: string): void {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        const plan = active.plan;

        plan.result.status = status;
        if (response && !active.mailError) {
            plan.result.response = response;
        }
        if (err) {
            plan.result.error = err;
            if (status === 'rejected' && !err.command) {
                err.command = active.lastReply;
            }
        }
        if (active.mailError) {
            plan.result.response = active.mailError.response;
        }

        for (const recipient of plan.recipients) {
            const rejection = active.rejectedErrors.find(rejectedError => rejectedError.recipient === recipient.address);

            if (status === 'accepted') {
                // a recipient refused at RCPT time stays rejected when the rest of its
                // transaction went through, and a recipient an LMTP server refused per
                // recipient keeps that state as well
                if (recipient.result.status === 'failed') {
                    continue;
                }
                if (rejection) {
                    recipient.result.status = 'rejected';
                    recipient.result.response = rejection.response;
                    recipient.result.error = rejection;
                    continue;
                }
                recipient.result.status = 'accepted';
                if (response) {
                    recipient.result.response = response;
                }
                continue;
            }

            if (status === 'rejected') {
                recipient.result.status = 'rejected';
                if (active.mailError) {
                    // MAIL FROM was refused: every RCPT TO of the transaction went unanswered
                    recipient.result.response = active.mailError.response;
                    recipient.result.error = active.mailError;
                } else {
                    recipient.result.response = rejection?.response || response;
                    recipient.result.error = rejection || err;
                }
            } else {
                // DATA was refused: the recipients were taken at RCPT time but the message did
                // not go through
                recipient.result.status = 'failed';
                recipient.result.response = response;
                recipient.result.error = err || this._formatError('Message failed', 'EMESSAGE', response, 'DATA');
            }
        }

        // the transaction is over, the connection is between transactions again
        envelope.activeTransaction = false;
        envelope.rcptQueue = [];
        envelope.rejected = [];
        envelope.rejectedErrors = [];
        envelope.accepted = [];

        // A failed DATA ends the delivery of this message, and so does a refused MAIL FROM: the
        // sender is the same for every group, so a later one would be refused in the same way.
        // Whatever groups were not attempted yet stay pending, and nothing is sent again. A
        // transaction whose every RCPT TO was refused affects only itself, a later group can
        // still reach its recipients
        if (status === 'failed' || (status === 'rejected' && active.mailError)) {
            return this._finishSend();
        }

        this._advanceTransaction();
    }

    /**
     * Starts the next planned transaction, or ends the send once there is none left
     * @internal
     */
    _advanceTransaction(): void {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        const transactions = envelope.transactions || [];
        const next = transactions.findIndex(transaction => transaction.result.status === 'pending');
        if (next < 0) {
            return this._finishSend();
        }
        this._beginTransaction(next);
    }

    /**
     * Builds the error for a transaction the server took no recipient for
     *
     * @param active The transaction
     * @param str The reply being handled
     * @internal
     */
    _allRecipientsRejectedError(active: SMTPConnectionActiveTransaction, str?: string): NodemailerError {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        // report a temporary rejection when there is one, taking the last reply would mark the
        // whole message as permanently failed although some recipients were only deferred
        const deferred = active.rejectedErrors.find(rejectedErr => rejectedErr.responseCode && rejectedErr.responseCode < 500);
        const lastRejected = active.rejectedErrors[active.rejectedErrors.length - 1];
        const reply = deferred?.response ?? (active.pipelined && lastRejected ? lastRejected.response : str) ?? '';
        const err = this._formatError("Can't send mail - all recipients were rejected", 'EENVELOPE', reply, 'RCPT TO');
        err.rejected = active.rejected.map(recipient => recipient.address);
        err.rejectedErrors = active.rejectedErrors;
        envelope.rejected = err.rejected;
        envelope.rejectedErrors = active.rejectedErrors;
        return err;
    }

    /**
     * Starts the DATA phase of a transaction whose RCPT TO commands were accepted
     * @param active The transaction
     * @internal
     */
    _startData(active: SMTPConnectionActiveTransaction): void {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        envelope.accepted = active.accepted.map(recipient => recipient.address);
        envelope.rejected = active.rejected.map(recipient => recipient.address);
        envelope.rejectedErrors = active.rejectedErrors.slice();

        this._messageStartedAt = Date.now();

        const dataStream = this._createSendStream(active, (err, str) => {
            if (err) {
                return this._completeTransaction(active, 'failed', err, err.response);
            }
            this._lastTransactionResponse = str as string;
            this._messageSize = dataStream.outByteCount;
            active.plan.result.response = str as string;
            return this._completeTransaction(active, 'accepted', undefined, str as string);
        });

        this._feedMessage(dataStream, active);
    }

    /**
     * Gets the raw message for a DATA phase. The first transaction uses the message handed to
     * send(), later transactions replay the bytes captured from that one (or a fresh stream if
     * the caller passed a factory), so every transaction sends exactly the same message
     *
     * @returns The message source
     * @internal
     */
    _getMessageSource(): Readable | Buffer | string | false {
        const pending = this._pendingSend;
        if (!pending) {
            return false;
        }
        if (this._messageReplay) {
            return this._messageReplay;
        }
        if (typeof pending.stream === 'function') {
            return (pending.stream as () => Readable)();
        }
        return pending.stream as Readable | Buffer | string | false;
    }

    /**
     * Pipes the message source into the DATA stream of the current transaction and captures the
     * bytes when they are needed again for a later transaction
     *
     * @param dataStream DATA stream of the transaction
     * @param active Transaction that reads the message
     * @internal
     */
    _feedMessage(dataStream: DataStream, active: SMTPConnectionActiveTransaction): void {
        const pending = this._pendingSend;
        if (!pending) {
            dataStream.destroy(this._formatError('Message stream is not available anymore', 'ESTREAM', false, 'API'));
            return;
        }

        const envelope = this._envelope as SMTPConnectionEnvelope;
        // The first transaction captures the exact encoded bytes when another transaction still
        // follows, and every later transaction replays that copy. This keeps one logical message
        // byte-identical across its transactions and makes one-time readable content, such as an
        // attachment stream, usable for all of them. A message delivered in a single transaction
        // is never buffered in memory. A message the server may refuse is still captured, so a
        // later group can be given the same bytes even when the first group failed
        const remaining = (envelope.transactions || []).filter(transaction => transaction.result.status === 'pending').length;
        // the transaction being sent is still pending at this point, so more than one pending
        // transaction means this one is not the last
        const capture = !this._messageReplay && remaining > 1;

        const source = this._getMessageSource();
        if (!source) {
            dataStream.destroy(this._formatError('Message stream is not available anymore', 'ESTREAM', false, 'API'));
            return;
        }

        const onSourceError = (err: Error) => {
            dataStream.destroy(err);
        };

        if (typeof (source as Readable).pipe !== 'function') {
            if (capture) {
                this._messageReplay = source as Buffer | string;
            }
            dataStream.write(source as Buffer | string);
            dataStream.end();
            return;
        }

        const stream = source as Readable;
        active.messageStream = stream;
        stream.on('error', onSourceError);

        if (capture) {
            const chunks: Buffer[] = [];
            const captureData = (chunk: Buffer | string) => {
                chunks.push(Buffer.isBuffer(chunk) ? Buffer.from(chunk) : Buffer.from(chunk, 'utf8'));
            };
            const captureEnd = () => {
                this._messageReplay = Buffer.concat(chunks);
            };
            stream.on('data', captureData);
            stream.once('end', captureEnd);
            dataStream.once('close', () => {
                stream.removeListener('data', captureData);
                stream.removeListener('end', captureEnd);
            });
        }

        stream.once('end', () => stream.removeListener('error', onSourceError));
        stream.pipe(dataStream);
    }

    /**
     * Resets the per-message state after a send finished, so a connection that stays open for
     * another message starts clean
     * @internal
     */
    _clearSendState(): void {
        this._messageReplay = false;
        this._envelopeCallback = false;
        this._envelopeStartedAt = 0;
        this._messageStartedAt = 0;
        this._messageSize = 0;
        this._lastTransactionResponse = false;
        this._envelopeUseSmtpUtf8 = false;
    }

    /**
     * Finishes the send once every transaction reached a final state and hands the result to the
     * callback of send()
     * @internal
     */
    _finishSend(): void {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        const callback = this._envelopeCallback;
        if (!callback) {
            return;
        }
        this._envelopeCallback = false;

        const accepted: string[] = [];
        const rejected: string[] = [];
        const rejectedErrors: NodemailerError[] = [];
        for (const recipient of envelope.recipientResults || []) {
            if (recipient.status === 'accepted') {
                accepted.push(recipient.address);
            } else if (recipient.status === 'rejected') {
                rejected.push(recipient.address);
                if (recipient.error) {
                    rejectedErrors.push(recipient.error);
                }
            }
        }

        const result: SMTPConnectionSendInfo = {
            accepted,
            rejected,
            envelopeTime: Date.now() - this._envelopeStartedAt,
            messageTime: Date.now() - (this._messageStartedAt || this._envelopeStartedAt),
            messageSize: this._messageSize,
            response: this._lastTransactionResponse || ''
        };
        if (this._ehloLines && this._ehloLines.length) {
            result.ehlo = this._ehloLines;
        }
        if (rejectedErrors.length) {
            result.rejectedErrors = rejectedErrors;
        }

        const transactions: SMTPConnectionTransactionResult[] = (envelope.transactions || []).map(transaction => {
            const transactionResult = transaction.result;
            if (transactionResult.status === 'accepted') {
                const acceptedInTransaction = transaction.recipients.filter(recipient => recipient.result.status === 'accepted');
                if (acceptedInTransaction.length) {
                    transactionResult.response = acceptedInTransaction[acceptedInTransaction.length - 1].result.response || transactionResult.response;
                }
            }
            return transactionResult;
        });
        result.transactions = transactions;
        result.recipients = envelope.recipientResults;
        if (envelope.dsnSkipped?.length) {
            result.dsn = envelope.dsnSkipped;
        }

        const anyAccepted = transactions.some(transaction => transaction.status === 'accepted');
        const anyFailed = transactions.some(transaction => transaction.status === 'failed');
        // A failing DATA refuses the message for that group; even when an earlier group went
        // out, the message as a whole did not reach every recipient, so the send reports the
        // failure. The per-transaction and per-recipient bookkeeping stays on the error
        if (anyAccepted && !anyFailed) {
            result.response = this._lastTransactionResponse || result.response;
            const serverMessageId = parseServerMessageId(result.response, this.options.host);
            if (serverMessageId) {
                result.serverMessageId = serverMessageId;
            }
            this._clearSendState();
            return callback(null, result);
        }

        // nothing went through: report an error, with the per-transaction and per-recipient
        // bookkeeping still on it so the caller can see which group failed and how
        const failedTransaction = transactions.find(transaction => transaction.status === 'failed');
        const errorOptions: (NodemailerError | null | undefined)[] = [];
        if (failedTransaction?.error) {
            errorOptions.push(failedTransaction.error);
        }
        for (const transaction of transactions) {
            if (transaction.status === 'rejected' && transaction.error) {
                errorOptions.push(transaction.error);
            }
        }
        const firstError = errorOptions.find((candidate): candidate is NodemailerError => !!candidate);
        // a fresh error object, so the per-transaction error stays the reason of that one
        // transaction and does not grow a reference cycle through the bookkeeping
        const err = this._formatError(
            firstError ? firstError.message.replace(/: .*$/s, '') : 'Message failed',
            firstError?.code || 'EMESSAGE',
            firstError?.response,
            firstError?.command
        );
        err.transactions = transactions;
        err.recipients = envelope.recipientResults;
        err.rejected = rejected;
        err.rejectedErrors = rejectedErrors;
        if (envelope.dsnSkipped?.length) {
            err.dsn = envelope.dsnSkipped;
        }
        this._clearSendState();
        return callback(err);
    }

    /**
     * Sends RCPT TO for a recipient of an active transaction and queues the handler for the reply
     *
     * @param recipient Planned recipient
     * @param active The transaction it belongs to
     * @internal
     */
    _sendRcpt(recipient: SMTPConnectionPlannedRecipient, active: SMTPConnectionActiveTransaction): void {
        active.recipientQueue.push(recipient);
        this._responseActions.push(str => {
            this._actionRCPT(str, active);
        });
        this._sendCommand('RCPT TO:<' + recipient.address + '>' + this._getDsnRcptToArgs(recipient.dsn));
    }

    /**
     * NOTIFY and ORCPT of a recipient. A server without DSN support gets neither
     *
     * @param dsn Effective DSN settings of the recipient, null when it has none
     * @returns The RCPT TO parameters, including the leading space, or an empty string
     * @internal
     */
    _getDsnRcptToArgs(dsn: SMTPEnvelopeDsn | null): string {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        const args: string[] = [];
        if (dsn && envelope.dsnSupported) {
            if (dsn.notify) {
                args.push('NOTIFY=' + shared.encodeXText(dsn.notify as string));
            }
            if (dsn.orcpt) {
                args.push('ORCPT=' + shared.encodeXText(dsn.orcpt as string));
            }
        }
        return args.length ? ' ' + args.join(' ') : '';
    }

    /** @internal */
    _setDsnEnvelope(params: SMTPEnvelopeDsn): SMTPEnvelopeDsn {
        let ret = (params.ret || params.return || '').toString().toUpperCase() || null;
        if (ret) {
            switch (ret) {
                case 'HDRS':
                case 'HEADERS':
                    ret = 'HDRS';
                    break;
                case 'FULL':
                case 'BODY':
                    ret = 'FULL';
                    break;
            }
        }

        if (ret && !['FULL', 'HDRS'].includes(ret)) {
            throw new Error('ret: ' + JSON.stringify(ret));
        }

        const envid = (params.envid || params.id || '').toString() || null;

        let notify = params.notify || null;
        if (notify) {
            if (typeof notify === 'string') {
                notify = notify.split(',');
            }
            notify = notify.map(n => n.trim().toUpperCase());
            const validNotify = ['NEVER', 'SUCCESS', 'FAILURE', 'DELAY'];
            const invalidNotify = notify.filter(n => !validNotify.includes(n));
            if (invalidNotify.length || (notify.length > 1 && notify.includes('NEVER'))) {
                throw new Error('notify: ' + JSON.stringify(notify.join(',')));
            }
            notify = notify.join(',');
        }

        let orcpt = (params.recipient || params.orcpt || '').toString() || null;
        if (orcpt && orcpt.indexOf(';') < 0) {
            orcpt = 'rfc822;' + orcpt;
        }

        return {
            ret,
            envid,
            notify,
            orcpt
        };
    }

    /** @internal */
    _createSendStream(active: SMTPConnectionActiveTransaction, callback: SMTPConnectionResponseCallback): DataStream {
        const dataStream = new DataStream();
        if (this.options.lmtp) {
            active.accepted.forEach((recipient, i) => {
                const final = i === active.accepted.length - 1;
                this._responseActions.push(str => {
                    this._actionLMTPStream(recipient.address, final, str, callback);
                });
            });
        } else {
            this._responseActions.push(str => {
                this._actionSMTPStream(str, callback);
            });
        }

        this._currentDataStream = dataStream;
        dataStream.pipe(this._socket as net.Socket, {
            end: false
        });

        if (this.options.debug) {
            const logStream = new PassThrough();
            logStream.on('readable', () => {
                let chunk: Buffer;
                while ((chunk = logStream.read())) {
                    this.logger.debug(
                        {
                            tnx: 'message'
                        },
                        chunk.toString('binary').replace(/\r?\n$/, '')
                    );
                }
            });
            dataStream.pipe(logStream);
        }

        dataStream.once('end', () => {
            if (this._currentDataStream === dataStream) {
                this._currentDataStream = false;
            }
            this.logger.info(
                {
                    tnx: 'message',
                    inByteCount: dataStream.inByteCount,
                    outByteCount: dataStream.outByteCount
                },
                '<%s bytes encoded mime message (source size %s bytes)>',
                dataStream.outByteCount,
                dataStream.inByteCount
            );
        });

        return dataStream;
    }

    /** ACTIONS **/

    /**
     * Will be run after the connection is created and the server sends
     * a greeting. If the incoming message starts with 220 initiate
     * SMTP session by sending EHLO command
     *
     * @param str Message from the server
     * @internal
     */
    _actionGreeting(str: string): void {
        this._clearPhase();

        if (str.substr(0, 3) !== '220') {
            this._onError(new Error('Invalid greeting. response=' + str), 'EPROTOCOL', str, 'CONN');
            return;
        }

        if (this.options.lmtp) {
            this._responseActions.push(this._actionLHLO);
            this._sendCommand('LHLO ' + this.name);
        } else {
            this._responseActions.push(this._actionEHLO);
            this._sendCommand('EHLO ' + this.name);
        }
    }

    /**
     * Handles server response for LHLO command. If it yielded in
     * error, emit 'error', otherwise treat this as an EHLO response
     *
     * @param str Message from the server
     * @internal
     */
    _actionLHLO(str: string): void {
        if (str.charAt(0) !== '2') {
            this._onError(new Error('Invalid LHLO. response=' + str), 'EPROTOCOL', str, 'LHLO');
            return;
        }

        this._actionEHLO(str);
    }

    /**
     * Handles server response for EHLO command. If it yielded in
     * error, try HELO instead, otherwise initiate TLS negotiation
     * if STARTTLS is supported by the server or move into the
     * authentication phase.
     *
     * @param str Message from the server
     * @internal
     */
    _actionEHLO(str: string): void {
        if (str.substr(0, 3) === '421') {
            this._onError(new Error('Server terminates connection. response=' + str), 'ECONNECTION', str, 'EHLO');
            return;
        }

        if (str.charAt(0) !== '2') {
            if (this.options.requireTLS) {
                this._onError(new Error('EHLO failed but HELO does not support required STARTTLS. response=' + str), 'ECONNECTION', str, 'EHLO');
                return;
            }

            // Try HELO instead
            this._responseActions.push(this._actionHELO);
            this._sendCommand('HELO ' + this.name);
            return;
        }

        // Detect if the server supports STARTTLS
        if (!this.secure && !this.options.ignoreTLS && (/[ -]STARTTLS\b/im.test(str) || this.options.requireTLS)) {
            // kept for opportunisticTLS, a session that stays in plaintext still has these extensions
            this._plaintextEhlo = str;
            this._sendCommand('STARTTLS');
            this._responseActions.push(this._actionSTARTTLS);
            return;
        }

        this._parseEhloExtensions(str);
        this.emit('connect');
    }

    /**
     * Reads the extensions and the authentication mechanisms out of an EHLO response
     *
     * @param str EHLO response from the server
     * @internal
     */
    _parseEhloExtensions(str: string): void {
        let match: RegExpMatchArray | null;

        this._ehloLines = str
            .split(/\r?\n/)
            .map(line => line.replace(/^\d+[ -]/, '').trim())
            .filter(line => line)
            .slice(1);

        // Detect if the server supports SMTPUTF8
        if (/[ -]SMTPUTF8\b/im.test(str)) {
            this._supportedExtensions.push('SMTPUTF8');
        }

        // Detect if the server supports DSN
        if (/[ -]DSN\b/im.test(str)) {
            this._supportedExtensions.push('DSN');
        }

        // Detect if the server supports 8BITMIME
        if (/[ -]8BITMIME\b/im.test(str)) {
            this._supportedExtensions.push('8BITMIME');
        }

        // Detect if the server supports REQUIRETLS (RFC 8689)
        if (/[ -]REQUIRETLS\b/im.test(str)) {
            this._supportedExtensions.push('REQUIRETLS');
        }

        // Detect if the server supports PIPELINING
        if (/[ -]PIPELINING\b/im.test(str)) {
            this._supportedExtensions.push('PIPELINING');
        }

        // Detect if the server supports AUTH
        if (/[ -]AUTH\b/i.test(str)) {
            this.allowsAuth = true;
        }

        // Detect the advertised SASL mechanisms. The list is split into whole tokens rather
        // than searched for each name with a pattern: the patterns this replaced let two
        // whitespace runs overlap and backtracked quadratically over an AUTH line padded with
        // spaces, so a hostile server could stall the event loop from its EHLO reply
        // (GHSA-4ffr-jq9g-5ffx).
        const authMechanisms = new Set<string>();
        for (const line of this._ehloLines) {
            const authMatch = /^AUTH[\s=](.*)/i.exec(line);
            if (authMatch) {
                for (const mechanism of authMatch[1].split(/[\s=]+/)) {
                    authMechanisms.add(mechanism.toUpperCase());
                }
            }
        }
        // listed in order of preference, the first one the credentials allow is used
        for (const mechanism of ['PLAIN', 'LOGIN', 'CRAM-MD5', 'XOAUTH2']) {
            if (authMechanisms.has(mechanism)) {
                this._supportedAuth.push(mechanism);
            }
        }

        // Detect if the server supports SIZE extensions (and the max allowed size)
        if ((match = str.match(/[ -]SIZE(?:[ \t]+(\d+))?/im))) {
            this._supportedExtensions.push('SIZE');
            this._maxAllowedSize = Number(match[1]) || 0;
        }
    }

    /**
     * Handles server response for HELO command. If it yielded in
     * error, emit 'error', otherwise move into the authentication phase.
     *
     * @param str Message from the server
     * @internal
     */
    _actionHELO(str: string): void {
        if (str.charAt(0) !== '2') {
            this._onError(new Error('Invalid HELO. response=' + str), 'EPROTOCOL', str, 'HELO');
            return;
        }

        // assume that authentication is enabled (most probably is not though)
        this.allowsAuth = true;

        this.emit('connect');
    }

    /**
     * Handles server response for STARTTLS command. If there's an error
     * try HELO instead, otherwise initiate TLS upgrade. If the upgrade
     * succeedes restart the EHLO
     *
     * @param str Message from the server
     * @internal
     */
    _actionSTARTTLS(str: string): void {
        if (str.charAt(0) !== '2') {
            if (this.options.opportunisticTLS) {
                this.logger.info(
                    {
                        tnx: 'smtp'
                    },
                    'Failed STARTTLS upgrade, continuing unencrypted'
                );
                // the plaintext session goes on with what the server announced for it, except for
                // AUTH: credentials are not sent over a connection that failed to encrypt
                if (this._plaintextEhlo) {
                    this._parseEhloExtensions(this._plaintextEhlo);
                    this._plaintextEhlo = false;
                    this.allowsAuth = false;
                    this._supportedAuth = [];
                }
                this.emit('connect');
                return;
            }
            this._onError(new Error('Error upgrading connection with STARTTLS'), 'ETLS', str, 'STARTTLS');
            return;
        }

        this._upgradeConnection((err, secured) => {
            if (err) {
                this._onError(new Error('Error initiating TLS - ' + (err.message || err)), 'ETLS', false, 'STARTTLS');
                return;
            }

            this.logger.info(
                {
                    tnx: 'smtp'
                },
                'Connection upgraded with STARTTLS'
            );

            if (secured) {
                // restart session
                if (this.options.lmtp) {
                    this._responseActions.push(this._actionLHLO);
                    this._sendCommand('LHLO ' + this.name);
                } else {
                    this._responseActions.push(this._actionEHLO);
                    this._sendCommand('EHLO ' + this.name);
                }
            } else {
                this.emit('connect');
            }
        });
    }

    /**
     * Handle the response for AUTH LOGIN command. We are expecting
     * '334 VXNlcm5hbWU6' (base64 for 'Username:'). Data to be sent as
     * response needs to be base64 encoded username. We do not need
     * exact match but settle with 334 response in general as some
     * hosts invalidly use a longer message than VXNlcm5hbWU6
     *
     * @param str Message from the server
     * @param callback Callback to run once the authentication sequence completes
     * @internal
     */
    _actionAUTH_LOGIN_USER(str: string, callback: SMTPConnectionCallback): void {
        if (!/^334[ -]/.test(str)) {
            // expecting '334 VXNlcm5hbWU6'
            callback(this._formatError('Invalid login sequence while waiting for "334 VXNlcm5hbWU6"', 'EAUTH', str, 'AUTH LOGIN'));
            return;
        }

        this._responseActions.push(str => {
            this._actionAUTH_LOGIN_PASS(str, callback);
        });

        this._sendCommand(Buffer.from((this._auth.credentials as SMTPConnectionCredentials).user + '', 'utf-8').toString('base64'));
    }

    /**
     * Handle the response for AUTH CRAM-MD5 command. We are expecting
     * '334 <challenge string>'. Data to be sent as response needs to be
     * base64 decoded challenge string, MD5 hashed using the password as
     * a HMAC key, prefixed by the username and a space, and finally all
     * base64 encoded again.
     *
     * @param str Message from the server
     * @param callback Callback to run once the authentication sequence completes
     * @internal
     */
    _actionAUTH_CRAM_MD5(str: string, callback: SMTPConnectionCallback): void {
        const challengeMatch = str.match(/^334\s+(.+)$/);

        if (!challengeMatch) {
            return callback(this._formatError('Invalid login sequence while waiting for server challenge string', 'EAUTH', str, 'AUTH CRAM-MD5'));
        }

        // Decode from base64
        const base64decoded = Buffer.from(challengeMatch[1], 'base64').toString('ascii');
        const hmacMD5 = crypto.createHmac('md5', (this._auth.credentials as SMTPConnectionCredentials).pass as string);

        hmacMD5.update(base64decoded);

        const prepended = (this._auth.credentials as SMTPConnectionCredentials).user + ' ' + hmacMD5.digest('hex');

        this._responseActions.push(str => {
            this._actionAUTH_CRAM_MD5_PASS(str, callback);
        });

        this._sendCommand(
            Buffer.from(prepended).toString('base64'),
            // hidden hash for logs
            Buffer.from((this._auth.credentials as SMTPConnectionCredentials).user + ' /* secret */').toString('base64')
        );
    }

    /**
     * Handles the response to CRAM-MD5 authentication, if there's no error,
     * the user can be considered logged in. Start waiting for a message to send
     *
     * @param str Message from the server
     * @param callback Callback to run once the authentication sequence completes
     * @internal
     */
    _actionAUTH_CRAM_MD5_PASS(str: string, callback: SMTPConnectionCallback): void {
        if (!str.match(/^235\s+/)) {
            return callback(this._formatError('Invalid login sequence while waiting for "235"', 'EAUTH', str, 'AUTH CRAM-MD5'));
        }

        this.logger.info(
            {
                tnx: 'smtp',
                username: this._auth.user,
                action: 'authenticated',
                method: this._authMethod
            },
            'User %s authenticated',
            JSON.stringify(this._auth.user)
        );
        this.authenticated = true;
        callback(null, true);
    }

    /**
     * Handle the response for AUTH LOGIN command. We are expecting
     * '334 UGFzc3dvcmQ6' (base64 for 'Password:'). Data to be sent as
     * response needs to be base64 encoded password.
     *
     * @param str Message from the server
     * @param callback Callback to run once the authentication sequence completes
     * @internal
     */
    _actionAUTH_LOGIN_PASS(str: string, callback: SMTPConnectionCallback): void {
        if (!/^334[ -]/.test(str)) {
            // expecting '334 UGFzc3dvcmQ6'
            return callback(this._formatError('Invalid login sequence while waiting for "334 UGFzc3dvcmQ6"', 'EAUTH', str, 'AUTH LOGIN'));
        }

        this._responseActions.push(str => {
            this._actionAUTHComplete(str, callback);
        });

        this._sendCommand(
            Buffer.from(((this._auth.credentials as SMTPConnectionCredentials).pass || '').toString(), 'utf-8').toString('base64'),
            // Hidden pass for logs
            Buffer.from('/* secret */', 'utf-8').toString('base64')
        );
    }

    /**
     * Handles the response for authentication, if there's no error,
     * the user can be considered logged in. Start waiting for a message to send
     *
     * @param str Message from the server
     * @param isRetry True if this is a retry after a failed login, or the callback itself
     * @param [callback] Callback to run once the authentication sequence completes
     * @internal
     */
    _actionAUTHComplete(str: string, isRetry: boolean | SMTPConnectionCallback, callback?: SMTPConnectionCallback): void {
        if (!callback && typeof isRetry === 'function') {
            callback = isRetry;
            isRetry = false;
        }

        if (str.substr(0, 3) === '334') {
            this._responseActions.push(str => {
                if (isRetry || this._authMethod !== 'XOAUTH2') {
                    this._actionAUTHComplete(str, true, callback);
                } else {
                    // fetch a new OAuth2 access token
                    setImmediate(() => this._handleXOauth2Token(true, callback!));
                }
            });
            this._sendCommand('');
            return;
        }

        if (str.charAt(0) !== '2') {
            this.logger.info(
                {
                    tnx: 'smtp',
                    username: this._auth.user,
                    action: 'authfail',
                    method: this._authMethod
                },
                'User %s failed to authenticate',
                JSON.stringify(this._auth.user)
            );
            return callback!(this._formatError('Invalid login', 'EAUTH', str, 'AUTH ' + this._authMethod));
        }

        this.logger.info(
            {
                tnx: 'smtp',
                username: this._auth.user,
                action: 'authenticated',
                method: this._authMethod
            },
            'User %s authenticated',
            JSON.stringify(this._auth.user)
        );
        this.authenticated = true;
        callback!(null, true);
    }

    /**
     * Handle response for a MAIL FROM: command of the active transaction
     *
     * @param str Message from the server
     * @param active The transaction it belongs to
     * @internal
     */
    _actionMAIL(str: string, active: SMTPConnectionActiveTransaction): void {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        active.lastReply = 'MAIL FROM';
        if (Number(str.charAt(0)) !== 2) {
            const message =
                this._usingSmtpUtf8 && /^550 /.test(str) && /[\x80-\uFFFF]/.test(envelope.from as string)
                    ? 'Internationalized mailbox name not allowed'
                    : 'Mail command failed';
            active.mailError = this._formatError(message, 'EENVELOPE', str, 'MAIL FROM');
            envelope.mailError = active.mailError;
        }

        this._advanceEnvelope(str, active);
    }

    /**
     * Handle response for a RCPT TO: command of an active transaction
     *
     * @param str Message from the server
     * @param active The transaction it belongs to
     * @internal
     */
    _actionRCPT(str: string, active: SMTPConnectionActiveTransaction): void {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        active.lastReply = 'RCPT TO';
        const recipient = active.recipientQueue.shift() as SMTPConnectionPlannedRecipient;
        if (Number(str.charAt(0)) !== 2) {
            // this is a soft error
            const message =
                this._usingSmtpUtf8 && /^553 /.test(str) && /[\x80-\uFFFF]/.test(recipient.address)
                    ? 'Internationalized mailbox name not allowed'
                    : 'Recipient command failed';
            active.rejected.push(recipient);
            // store error for the failed recipient
            const err = this._formatError(message, 'EENVELOPE', str, 'RCPT TO');
            err.recipient = recipient.address;
            active.rejectedErrors.push(err);
            envelope.rejected.push(recipient.address);
            envelope.rejectedErrors.push(err);
            envelope.rcptQueue = active.rcptQueue.map(queued => queued.address);
        } else {
            active.accepted.push(recipient);
            envelope.accepted.push(recipient.address);
            envelope.rcptQueue = active.rcptQueue.map(queued => queued.address);
        }

        this._advanceEnvelope(str, active);
    }

    /**
     * Moves a transaction on after a reply to MAIL FROM or RCPT TO. A pipelined transaction sent
     * every command at once and is decided by the reply to DATA. Otherwise the commands go one at
     * a time: the next recipient, or once every reply is in, DATA or the error that ends it
     *
     * @param str The reply that was handled
     * @param active The transaction
     * @internal
     */
    _advanceEnvelope(str: string, active: SMTPConnectionActiveTransaction): void {
        if (active.pipelined) {
            return;
        }

        if (active.mailError) {
            return this._completeTransaction(active, 'rejected', active.mailError, str);
        }

        if (active.rcptQueue.length) {
            return this._sendRcpt(active.rcptQueue.shift() as SMTPConnectionPlannedRecipient, active);
        }

        if (active.recipientQueue.length) {
            // replies still to come
            return;
        }

        if (!active.accepted.length) {
            return this._completeTransaction(active, 'rejected', this._allRecipientsRejectedError(active, str), str);
        }

        this._responseActions.push(str => this._actionDATA(str, active));
        this._sendCommand('DATA');
    }

    /**
     * Handle response for a DATA command of a transaction
     *
     * @param str Message from the server
     * @param active The transaction
     * @internal
     */
    _actionDATA(str: string, active: SMTPConnectionActiveTransaction): void {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        active.lastReply = 'DATA';

        if (active.pipelined) {
            let err: NodemailerError | null = null;
            if (active.mailError) {
                err = active.mailError;
            } else if (!active.accepted.length) {
                err = this._allRecipientsRejectedError(active, str);
            }

            if (err) {
                if (/^3/.test(str)) {
                    if (active.mailError) {
                        // A server that refused the sender has no transaction to end, one that
                        // took DATA anyway can not be trusted with an empty message either.
                        // Drop the connection instead of answering it
                        this.close();
                        return this._completeTransaction(active, 'rejected', err, str);
                    }
                    // A server must refuse DATA without an accepted recipient, this one took it
                    // anyway. End the empty message, it has nobody to go to, so the session
                    // stays usable
                    this._responseActions.push(() => this._completeTransaction(active, 'rejected', err, str));
                    this._sendCommand('.');
                    return;
                }
                return this._completeTransaction(active, 'rejected', err, str);
            }
        }

        // response should be 354 but according to this issue https://github.com/eleith/emailjs/issues/24
        // some servers might use 250 instead, so lets check for 2 or 3 as the first digit
        if (!/^[23]/.test(str)) {
            return this._completeTransaction(active, 'failed', this._formatError('Data command failed', 'EENVELOPE', str, 'DATA'), str);
        }

        this._startData(active);
    }

    /**
     * Handle response for a DATA stream when using SMTP
     * We expect a single response that defines if the sending succeeded or failed
     *
     * @param str Message from the server
     * @param callback Callback to run with the final send result
     * @internal
     */
    _actionSMTPStream(str: string, callback: SMTPConnectionResponseCallback): void {
        if (Number(str.charAt(0)) !== 2) {
            return callback(this._formatError('Message failed', 'EMESSAGE', str, 'DATA'));
        }
        return callback(null, str);
    }

    /**
     * Handle response for a DATA stream
     * We expect a separate response for every recipient. All recipients can either
     * succeed or fail separately
     *
     * @param recipient The recipient this response applies to
     * @param final Is this the final recipient?
     * @param str Message from the server
     * @param callback Callback to run with the final send result
     * @internal
     */
    _actionLMTPStream(recipient: string, final: boolean, str: string, callback: SMTPConnectionResponseCallback): void {
        const envelope = this._envelope as SMTPConnectionEnvelope;
        const active = envelope.activeTransaction as SMTPConnectionActiveTransaction | false;
        if (Number(str.charAt(0)) !== 2) {
            // Message failed for this one recipient
            const err = this._formatError('Message failed for recipient ' + recipient, 'EMESSAGE', str, 'DATA');
            err.recipient = recipient;
            envelope.rejected.push(recipient);
            envelope.rejectedErrors.push(err);
            for (let i = 0, len = envelope.accepted.length; i < len; i++) {
                if (envelope.accepted[i] === recipient) {
                    envelope.accepted.splice(i, 1);
                }
            }
            if (active) {
                const planned = active.accepted.find(candidate => candidate.address === recipient);
                if (planned) {
                    active.accepted.splice(active.accepted.indexOf(planned), 1);
                    active.rejected.push(planned);
                    active.rejectedErrors.push(err);
                    planned.result.status = 'failed';
                    planned.result.response = str;
                    planned.result.error = err;
                }
            }
        }
        if (final) {
            return callback(null, str);
        }
    }

    /** @internal */
    _handleXOauth2Token(isRetry: boolean, callback: SMTPConnectionCallback): void {
        (this._auth.oauth2 as XOAuth2).getToken(isRetry, (err, accessToken) => {
            if (err) {
                this.logger.info(
                    {
                        tnx: 'smtp',
                        username: this._auth.user,
                        action: 'authfail',
                        method: this._authMethod
                    },
                    'User %s failed to authenticate',
                    JSON.stringify(this._auth.user)
                );
                return callback(this._formatError(err, 'EAUTH', false, 'AUTH XOAUTH2'));
            }
            this._responseActions.push(str => {
                this._actionAUTHComplete(str, isRetry, callback);
            });
            this._sendCommand(
                'AUTH XOAUTH2 ' + (this._auth.oauth2 as XOAuth2).buildXOAuth2Token(accessToken),
                //  Hidden for logs
                'AUTH XOAUTH2 ' + (this._auth.oauth2 as XOAuth2).buildXOAuth2Token('/* secret */')
            );
        });
    }

    /**
     *
     * @param command
     * @internal
     */
    _isDestroyedMessage(command: string): string | undefined {
        if (this._destroyed) {
            return 'Cannot ' + command + ' - smtp connection is already destroyed.';
        }

        if (this._socket) {
            if (this._socket.destroyed) {
                return 'Cannot ' + command + ' - smtp connection socket is already destroyed.';
            }

            if (!this._socket.writable) {
                return 'Cannot ' + command + ' - smtp connection socket is already half-closed.';
            }
        }
    }

    /** @internal */
    _getHostname(): string {
        // defaul hostname is machine hostname or [IP]
        let defaultHostname: string;
        try {
            defaultHostname = os.hostname() || '';
        } catch (_err) {
            // fails on windows 7
            defaultHostname = 'localhost';
        }

        // ignore if not FQDN
        if (!defaultHostname || defaultHostname.indexOf('.') < 0) {
            defaultHostname = '[127.0.0.1]';
        }

        // IP should be enclosed in []
        if (defaultHostname.match(/^\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}$/)) {
            defaultHostname = '[' + defaultHostname + ']';
        }

        return defaultHostname;
    }
}

/**
 * Type aliases in the layout of @types/nodemailer, so `SMTPConnection.Options` style references keep working
 */
declare namespace SMTPConnection {
    export type Options = SMTPConnectionOptions;
    export type AuthenticationType = SMTPConnectionAuth;
    export type AuthenticationTypeLogin = SMTPConnectionAuth;
    export type AuthenticationTypeOAuth2 = SMTPConnectionAuth;
    export type AuthenticationTypeCustom = SMTPConnectionAuth;
    export type AuthenticationCredentials = SMTPConnectionAuth;
    export type AuthenticationOAuth2 = SMTPConnectionAuth;
    export type Credentials = SMTPConnectionCredentials;
    export type OAuth2 = XOAuth2Options;
    export type Envelope = SMTPEnvelope;
    export type DSNOptions = SMTPEnvelopeDsn;
    export type DSNOption = SMTPEnvelopeDsnNotify;
    export type SentMessageInfo = SMTPConnectionSendInfo;
    export type SMTPError = NodemailerError;
    export type CustomAuthenticationContext = SMTPConnectionCustomAuthContext;
    export type CustomAuthenticationResponse = SMTPConnectionCustomAuthResponse;
    export type CustomAuthenticationHandlers = SMTPConnectionCustomAuthHandlers;
}

/** The same aliases as module level exports, for `import * as SMTPConnection` and `import SMTPConnection = require()` */
export type {
    SMTPConnectionOptions as Options,
    SMTPConnectionAuth as AuthenticationType,
    SMTPConnectionAuth as AuthenticationTypeLogin,
    SMTPConnectionAuth as AuthenticationTypeOAuth2,
    SMTPConnectionAuth as AuthenticationTypeCustom,
    SMTPConnectionAuth as AuthenticationCredentials,
    SMTPConnectionAuth as AuthenticationOAuth2,
    SMTPConnectionCredentials as Credentials,
    XOAuth2Options as OAuth2,
    SMTPEnvelope as Envelope,
    SMTPEnvelopeDsn as DSNOptions,
    SMTPEnvelopeDsnNotify as DSNOption,
    SMTPConnectionSendInfo as SentMessageInfo,
    NodemailerError as SMTPError,
    SMTPConnectionCustomAuthContext as CustomAuthenticationContext,
    SMTPConnectionCustomAuthResponse as CustomAuthenticationResponse,
    SMTPConnectionCustomAuthHandlers as CustomAuthenticationHandlers
};

export default SMTPConnection;
