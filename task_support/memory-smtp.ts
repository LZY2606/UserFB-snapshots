import { Duplex } from 'node:stream';

/**
 * One half of an in-memory TCP-like socket pair. Writes made on one half are emitted as
 * 'data' on the peer, so an SMTPConnection can talk to a scripted peer without binding a
 * port or touching the network. It implements the small net.Socket surface SMTPConnection
 * touches: on/once/write/end/destroy/resume come from Duplex, the socket option methods are
 * no-ops and the address fields are fixed loopback values
 */
export class MemorySocket extends Duplex {
    peer: MemorySocket | null = null;
    localAddress = '127.0.0.1';
    localPort = 51234;
    remoteAddress = '127.0.0.1';
    remotePort = 2525;

    constructor() {
        super({});
    }

    /** Connects two freshly created halves into a bidirectional pair */
    static pair(): [MemorySocket, MemorySocket] {
        const a = new MemorySocket();
        const b = new MemorySocket();
        a.peer = b;
        b.peer = a;
        return [a, b];
    }

    override _write(chunk: Buffer | string, _encoding: BufferEncoding, callback: (err?: Error | null) => void): void {
        const data = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
        // deliver on a later turn, the way a real TCP stack hands bytes to the peer's 'data'
        // handler. Synchronous delivery would let a server reply re-enter the client state
        // machine in the middle of its own write sequence
        setImmediate(() => {
            if (this.peer && !this.peer.destroyed) {
                this.peer.push(data);
            }
        });
        callback();
    }

    // cork()/uncork() coalesce several commands (a PIPELINING MAIL/RCPT/DATA batch) into one
    // write; honor that so the peer sees one chunk per batch instead of one chunk per command
    override _writev(chunks: Array<{ chunk: Buffer | string }>, callback: (err?: Error | null) => void): void {
        const data = Buffer.concat(chunks.map(entry => (Buffer.isBuffer(entry.chunk) ? entry.chunk : Buffer.from(entry.chunk))));
        setImmediate(() => {
            if (this.peer && !this.peer.destroyed) {
                this.peer.push(data);
            }
        });
        callback();
    }

    override _read(_size: number): void {
        // the peer pushes directly, nothing to pull
    }

    setTimeout(_ms: number): this {
        return this;
    }

    setKeepAlive(_enable?: boolean, _initialDelay?: number): this {
        return this;
    }

    setNoDelay(_noDelay?: boolean): this {
        return this;
    }

    override end(cb?: () => void): this {
        if (this.peer && !this.peer.destroyed) {
            this.peer.push(null);
        }
        return super.end(cb);
    }

    override destroy(err?: Error): this {
        if (this.peer && !this.peer.destroyed) {
            this.peer.push(null);
        }
        return super.destroy(err);
    }
}

export interface MemoryRcptRecord {
    address: string;
    notify: string | null;
    orcpt: string | null;
    accepted: boolean;
    response: string;
}

export interface MemoryTransaction {
    /** 1-based position of the transaction in the connection */
    index: number;
    mailFrom: string;
    ret: string | null;
    envid: string | null;
    rcpts: MemoryRcptRecord[];
    /** Raw message bytes as received between DATA and the lone dot, dot-unescaped */
    message: Buffer;
    /** Final reply to the message */
    finalResponse: string | null;
    dataAccepted: boolean;
}

export interface MemorySmtpOptions {
    /** Advertise the DSN extension and honor its parameters */
    dsn?: boolean;
    /** Advertise PIPELINING */
    pipelining?: boolean;
    /** Recipient addresses to refuse at RCPT TO with a 550 */
    rejectRecipients?: Set<string> | ((address: string) => boolean);
    /**
     * Decides the final DATA reply for a transaction (1-based index). Return a code such as
     * 451 or 554 to fail it, or null/250 to accept. Default accepts every transaction
     */
    dataReply?: (transactionIndex: number, transaction: MemoryTransaction) => number | null;
    /** Domain used in the greeting and EHLO */
    name?: string;
}

/**
 * A minimal, fully scripted SMTP server living on one half of a MemorySocket pair. It parses
 * MAIL FROM/RCPT TO/DATA, records the DSN parameters and the message bytes of every
 * transaction, and drives the replies the test configures. No network is involved
 */
export class MemorySmtpServer {
    readonly transactions: MemoryTransaction[] = [];
    /**
     * The SMTP verbs delivered in each separate write from the client. PIPELINING sends
     * MAIL/RCPT/DATA together in one batch, a non-pipelined connection sends one verb per batch
     */
    readonly commandBatches: string[][] = [];
    private buffer = '';
    private inData = false;
    private dataLines: string[] = [];
    private current: MemoryTransaction | null = null;
    private readonly socket: MemorySocket;
    private readonly options: Required<Pick<MemorySmtpOptions, 'dsn' | 'pipelining' | 'name'>> & MemorySmtpOptions;

    constructor(socket: MemorySocket, options: MemorySmtpOptions = {}) {
        this.socket = socket;
        this.options = {
            dsn: options.dsn ?? true,
            pipelining: options.pipelining ?? true,
            name: options.name || 'memory-smtp.example.test',
            rejectRecipients: options.rejectRecipients,
            dataReply: options.dataReply
        };
        socket.on('data', chunk => this.onData(chunk));
        socket.on('error', () => undefined);
        // greet immediately, like a real server accepting the connection
        this.reply(`220 ${this.options.name} ESMTP memory peer`);
    }

    private reply(text: string): void {
        if (!this.socket.destroyed) {
            this.socket.write(text + '\r\n');
        }
    }

    private onData(chunk: Buffer): void {
        const text = chunk.toString('binary');
        this.buffer += text;
        // one socket write is one command batch; the DATA payload arrives in later writes after
        // the 354 reply, so every line of a non-DATA write is an envelope command
        if (!this.inData) {
            const verbs = text
                .split(/\r?\n/)
                .filter(Boolean)
                .map(line => (line.indexOf(' ') < 0 ? line : line.slice(0, line.indexOf(' '))).toUpperCase());
            if (verbs.length) {
                this.commandBatches.push(verbs);
            }
        }
        let nl: number;
        // CRLF (and a bare LF tolerated) delimit commands and message lines
        while ((nl = this.buffer.indexOf('\n')) >= 0) {
            let line = this.buffer.slice(0, nl);
            this.buffer = this.buffer.slice(nl + 1);
            if (line.endsWith('\r')) {
                line = line.slice(0, -1);
            }
            if (this.inData) {
                this.handleDataLine(line);
            } else {
                this.handleCommand(line);
            }
        }
    }

    private handleCommand(line: string): void {
        const space = line.indexOf(' ');
        const verb = (space < 0 ? line : line.slice(0, space)).toUpperCase();
        const rest = space < 0 ? '' : line.slice(space + 1);

        switch (verb) {
            case 'EHLO':
            case 'LHLO': {
                const lines = [`250-${this.options.name} greets ${rest}`];
                lines.push('250-8BITMIME');
                if (this.options.dsn) {
                    lines.push('250-DSN');
                }
                if (this.options.pipelining) {
                    lines.push('250-PIPELINING');
                }
                lines.push('250 SMTPUTF8');
                this.reply(lines.join('\r\n'));
                return;
            }
            case 'MAIL': {
                const fromMatch = /FROM:<([^>]*)>/i.exec(rest);
                const mailFrom = fromMatch ? fromMatch[1] : '';
                this.current = {
                    index: this.transactions.length + 1,
                    mailFrom,
                    ret: this.param(rest, 'RET'),
                    envid: this.param(rest, 'ENVID'),
                    rcpts: [],
                    message: Buffer.alloc(0),
                    finalResponse: null,
                    dataAccepted: false
                };
                this.transactions.push(this.current);
                this.reply('250 Sender OK');
                return;
            }
            case 'RCPT': {
                const toMatch = /TO:<([^>]*)>/i.exec(rest);
                const address = toMatch ? toMatch[1] : '';
                const rejected = this.isRejected(address);
                const record: MemoryRcptRecord = {
                    address,
                    notify: this.param(rest, 'NOTIFY'),
                    orcpt: this.param(rest, 'ORCPT'),
                    accepted: !rejected,
                    response: rejected ? `550 mailbox ${address} does not exist` : '250 Recipient OK'
                };
                this.current?.rcpts.push(record);
                this.reply(record.response);
                return;
            }
            case 'DATA': {
                this.inData = true;
                this.dataLines = [];
                this.reply('354 End data with <CR><LF>.<CR><LF>');
                return;
            }
            case 'RSET': {
                this.current = null;
                this.reply('250 OK');
                return;
            }
            case 'QUIT': {
                this.reply('221 Bye');
                this.socket.end();
                return;
            }
            case 'NOOP': {
                this.reply('250 OK');
                return;
            }
            default: {
                this.reply('500 Command not recognized');
            }
        }
    }

    private handleDataLine(line: string): void {
        if (line === '.') {
            const transaction = this.current as MemoryTransaction;
            this.inData = false;
            transaction.message = Buffer.from(this.dataLines.join('\r\n'), 'binary');
            const code = this.options.dataReply ? this.options.dataReply(transaction.index, transaction) : 250;
            const finalCode = code && code !== 250 ? code : 250;
            transaction.dataAccepted = finalCode === 250;
            transaction.finalResponse = finalCode === 250 ? '250 Message accepted' : `${finalCode} transaction ${transaction.index} failed`;
            this.reply(transaction.finalResponse);
            return;
        }
        // remove SMTP dot-stuffing: the lone-dot terminator was handled above, every other line
        // that begins with a dot had one inserted by the sender
        this.dataLines.push(line.startsWith('.') ? line.slice(1) : line);
    }

    private param(rest: string, name: string): string | null {
        const match = new RegExp('\\b' + name + '=([^\\s]+)', 'i').exec(rest);
        return match ? match[1] : null;
    }

    private isRejected(address: string): boolean {
        const rule = this.options.rejectRecipients;
        if (!rule) {
            return false;
        }
        return typeof rule === 'function' ? rule(address) : rule.has(address);
    }
}

/**
 * Creates a connected in-memory SMTP pair. The returned clientSocket is handed straight to
 * `new SMTPConnection({ connection: clientSocket })`, while `server` records every transaction
 *
 * @param options Scripted server behavior
 */
export function createMemorySmtpPair(options: MemorySmtpOptions = {}): { clientSocket: MemorySocket; server: MemorySmtpServer } {
    const [clientSocket, serverSocket] = MemorySocket.pair();
    const server = new MemorySmtpServer(serverSocket, options);
    return { clientSocket, server };
}
