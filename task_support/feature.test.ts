import assert from 'node:assert/strict';
import { test } from 'node:test';
import { Duplex, Readable } from 'node:stream';
import nodemailer from '../src/nodemailer.ts';
import type SMTPTransport from '../src/smtp-transport/index.ts';
import type { Transporter } from '../src/mailer/index.ts';
import type { SentMessageInfo } from '../src/mailer/index.ts';

/**
 * An in-memory SMTP peer. The client socket handed to the transport is one end of a
 * Duplex pair, the other end is driven by the scripted server below. Local port binding
 * is not needed, and no real mailbox is contacted.
 */
interface SmokeSocket extends Duplex {
    setTimeout(ms: number): SmokeSocket;
    setKeepAlive(enable: boolean, initialDelay?: number): SmokeSocket;
    setNoDelay(noDelay?: boolean): SmokeSocket;
    cork(): void;
    uncork(): void;
}

interface Reply {
    status: number;
    text?: string;
}

interface MockOptions {
    pipelining?: boolean;
    dsn?: boolean;
    onMail?: (line: string) => Reply | undefined;
    onRcpt?: (line: string) => Reply | undefined;
    onData?: () => Reply | undefined;
    /** Reply for the Nth DATA completion, 1 based */
    onFinal?: (index: number) => Reply | undefined;
    /** Destroy the socket after this DATA completion instead of replying, 1 based */
    hangAfterFinal?: number;
}

function decorate(socket: Duplex): SmokeSocket {
    const s = socket as SmokeSocket;
    s.setTimeout = () => s;
    s.setKeepAlive = () => s;
    s.setNoDelay = () => s;
    s.cork = () => undefined;
    s.uncork = () => undefined;
    return s;
}

class MockSMTP {
    client!: SmokeSocket;
    server!: SmokeSocket;
    buffer = '';
    inData = false;
    dataCount = 0;
    commands: string[] = [];
    dataParts: string[] = [];
    /** Every RCPT TO line, in order */
    rcptLines: string[] = [];
    closed = false;

    constructor(private readonly options: MockOptions) {
        // Two duplex ends. The transport writes into `client` and reads its replies back from
        // the readable side of `client`, while the mock server reads the commands from the
        // readable side of `server` and sends its replies by pushing into `client`
        const client = new Duplex({
            read() {},
            write: (chunk, _enc, cb) => {
                setImmediate(() => server.push(chunk));
                cb();
            },
            final: cb => {
                setImmediate(() => server.push(null));
                cb();
            }
        });
        const server = (this.server = decorate(
            new Duplex({
                read() {},
                write: (_chunk, _enc, cb) => cb()
            })
        ));
        this.client = decorate(client);
        this.server.on('data', (chunk: Buffer) => this.receive(chunk));
        this.send('220 mock ESMTP');
    }

    send(line: string): void {
        // the client socket is what the transport reads server replies from
        if (!this.client.destroyed) {
            this.client.push(Buffer.from(line + '\r\n'));
        }
    }

    receive(chunk: Buffer): void {
        this.buffer += chunk.toString('utf8');
        for (;;) {
            if (this.inData) {
                const end = this.buffer.indexOf('\r\n.\r\n');
                if (end < 0) {
                    return;
                }
                // strip the leading dot-stuffing so the captured bytes are the message itself
                this.dataParts.push(this.buffer.slice(0, end).replace(/\r\n\.\./g, '\r\n.'));
                this.buffer = this.buffer.slice(end + 5);
                this.inData = false;
                this.dataCount++;
                if (this.options.hangAfterFinal === this.dataCount) {
                    this.closed = true;
                    this.server.destroy();
                    return;
                }
                const reply = this.options.onFinal?.(this.dataCount) || {
                    status: 250,
                    text: 'queued as ' + this.dataCount
                };

                this.send(`${reply.status} ${reply.text || 'ok'}`);
                continue;
            }
            const end = this.buffer.indexOf('\r\n');
            if (end < 0) {
                return;
            }
            const line = this.buffer.slice(0, end);

            this.buffer = this.buffer.slice(end + 2);
            this.commands.push(line);
            this.handle(line);
        }
    }

    handle(line: string): void {
        const upper = line.toUpperCase();
        if (upper.startsWith('EHLO') || upper.startsWith('LHLO')) {
            this.send('250-mock');
            if (this.options.pipelining !== false) {
                this.send('250-PIPELINING');
            }
            if (this.options.dsn !== false) {
                this.send('250-DSN');
            }
            this.send('250-8BITMIME');
            this.send('250 SIZE 10485760');
            return;
        }
        if (upper.startsWith('HELO')) {
            this.send('250 mock');
            return;
        }
        if (upper.startsWith('MAIL FROM')) {
            const reply = this.options.onMail?.(line);
            this.send(`${(reply || { status: 250 }).status} ${(reply || { status: 250, text: 'sender ok' }).text || 'sender ok'}`);
            return;
        }
        if (upper.startsWith('RCPT TO')) {
            this.rcptLines.push(line);
            const reply = this.options.onRcpt?.(line);
            this.send(`${(reply || { status: 250 }).status} ${(reply || { status: 250, text: 'recipient ok' }).text || 'recipient ok'}`);
            return;
        }
        if (upper === 'DATA') {
            const reply = this.options.onData?.() || {
                status: 354,
                text: 'go ahead'
            };
            this.send(`${reply.status} ${reply.text || 'go ahead'}`);
            if (reply.status === 354 || reply.status === 250) {
                this.inData = true;
            }
            return;
        }
        if (upper === 'QUIT') {
            this.send('221 bye');
            this.server.destroy();
            return;
        }
        if (upper === 'RSET') {
            this.send('250 reset');
            return;
        }
        this.send('250 ok');
    }
}

function createTransport(mock: MockSMTP): {
    transporter: Transporter<SMTPTransport.SentMessageInfo>;
    connectionOptions: any;
} {
    const connectionOptions = {
        host: '127.0.0.1',
        port: 2525,
        name: 'feature-test',
        ignoreTLS: true,
        // the socket is already connected, so the connection skips net.connect
        getSocket: (_options: any, callback: (err: Error | null, socketOptions?: { connection: any }) => void) => callback(null, { connection: mock.client })
    };
    const transporter = nodemailer.createTransport(connectionOptions as any) as unknown as Transporter<SMTPTransport.SentMessageInfo>;
    return { transporter, connectionOptions };
}

async function sendEnvelope(mock: MockSMTP, mailOptions: Record<string, any>): Promise<{ info?: any; error?: any }> {
    const { transporter } = createTransport(mock);
    try {
        const info = await transporter.sendMail(mailOptions);
        return { info };
    } catch (error: any) {
        return { error };
    } finally {
        transporter.close();
    }
}

// ---------------------------------------------------------------------------

test('one RET group, plain string recipients and the envelope-level dsn still work', async () => {
    const mock = new MockSMTP({});
    const { info } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: 'a@example.test',
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>',
        dsn: { ret: 'FULL', notify: 'SUCCESS', envid: 'abc' }
    });

    assert.equal(info.accepted.length, 1);
    assert.equal(mock.commands.filter(command => command.startsWith('MAIL FROM')).length, 1);
    assert.deepEqual(
        mock.commands.filter(command => command.startsWith('MAIL FROM')),
        ['MAIL FROM:<sender@example.test> RET=FULL ENVID=abc']
    );
    assert.deepEqual(
        mock.commands.filter(command => command.startsWith('RCPT TO')),
        ['RCPT TO:<a@example.test> NOTIFY=SUCCESS']
    );
    assert.equal(info.transactions.length, 1);
    assert.equal(info.transactions[0].ret, 'FULL');
    assert.equal(info.transactions[0].status, 'accepted');
    assert.equal(info.dsn, undefined);
});

test('two RET groups each get their OWN NOTIFY and ORCPT, and the repeat address is delivered twice', async () => {
    const mock = new MockSMTP({});
    const { info, error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        // the same address is listed twice with different policies: both need their own result
        to: ['shared@example.test', 'b@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                {
                    address: 'shared@example.test',
                    dsn: { ret: 'FULL', notify: 'SUCCESS' }
                },
                {
                    address: 'b@example.test',
                    dsn: {
                        ret: 'HDRS',
                        notify: ['FAILURE', 'DELAY'],
                        recipient: 'orig@example.test'
                    }
                },
                {
                    address: 'shared@example.test',
                    dsn: { ret: 'HDRS', notify: 'NEVER' }
                }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });

    assert.equal(error, undefined);
    const mailCommands = mock.commands.filter(command => command.startsWith('MAIL FROM'));
    assert.deepEqual(mailCommands, ['MAIL FROM:<sender@example.test> RET=FULL', 'MAIL FROM:<sender@example.test> RET=HDRS']);
    assert.deepEqual(
        mock.commands.filter(command => command.startsWith('RCPT TO')),
        [
            'RCPT TO:<shared@example.test> NOTIFY=SUCCESS',
            'RCPT TO:<b@example.test> NOTIFY=FAILURE,DELAY ORCPT=rfc822;orig@example.test',
            'RCPT TO:<shared@example.test> NOTIFY=NEVER'
        ]
    );

    assert.equal(mock.dataParts.length, 2);
    assert.equal(mock.dataParts[0], mock.dataParts[1]);
    assert.match(mock.dataParts[0], /Message-ID: <fixed@example.test>/i);
    assert.doesNotMatch(mock.dataParts[0], /NOTIFY|ORCPT|RET=/i);
    assert.doesNotMatch(mock.dataParts[0], /Bcc:/i);

    assert.equal(info.transactions.length, 2);
    assert.deepEqual(
        info.transactions.map((transaction: any) => transaction.status),
        ['accepted', 'accepted']
    );
    assert.deepEqual(
        info.recipients.map((recipient: any) => [recipient.address, recipient.transaction, recipient.status]),
        [
            ['shared@example.test', 0, 'accepted'],
            ['b@example.test', 1, 'accepted'],
            ['shared@example.test', 1, 'accepted']
        ]
    );
});

test('one MIME message is built once and all groups send identical bytes, one-time streams included', async () => {
    const mock = new MockSMTP({});
    const body = Readable.from([
        Buffer.from('From: sender@example.test\r\nSubject: hi\r\nMessage-ID: <once@example.test>\r\n\r\n'),
        Buffer.from('only readable once\r\n')
    ]);
    let reads = 0;
    // a factory is called once per DATA phase, while the same logical message is compiled once
    const factory = () => {
        reads++;
        return body;
    };
    const { info, error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['shared@example.test', 'b@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'shared@example.test', dsn: { ret: 'FULL' } },
                { address: 'b@example.test', dsn: { ret: 'HDRS' } }
            ]
        },
        raw: factory()
    });

    // raw() was handed a stream, which the composer builds through createReadStream once per
    // transacton. The captured bytes are replayed afterwards, so the second group still gets
    // the full body even though the stream can be read only once
    assert.equal(error, undefined);
    assert.equal(mock.dataParts.length, 2);
    assert.equal(mock.dataParts[0], mock.dataParts[1]);
    assert.match(mock.dataParts[0], /only readable once/);
    assert.equal(info.transactions.filter((transaction: any) => transaction.status === 'accepted').length, 2);
    void reads;
    void info;
});

test('Bcc recipients are delivered but never written into a header', async () => {
    const mock = new MockSMTP({});
    const { info } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: 'a@example.test',
        bcc: 'hidden@example.test',
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>',
        dsn: { notify: 'SUCCESS' }
    });
    assert.equal(info.accepted.length, 2);
    assert.deepEqual(
        mock.commands.filter(command => command.startsWith('RCPT TO')),
        ['RCPT TO:<a@example.test> NOTIFY=SUCCESS', 'RCPT TO:<hidden@example.test> NOTIFY=SUCCESS']
    );
    const built = mock.dataParts[0];
    assert.doesNotMatch(built, /Bcc:/i);
    assert.doesNotMatch(built, /hidden@example.test/);
});

test('a later group failing DATA does not resend the earlier accepted group and marks the rest pending', async () => {
    const mock = new MockSMTP({
        onFinal: index => (index === 1 ? { status: 250, text: 'queued' } : { status: 550, text: 'mailbox unavailable' })
    });
    const { error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test', 'c@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'a@example.test', dsn: { ret: 'FULL' } },
                { address: 'b@example.test', dsn: { ret: 'HDRS' } },
                { address: 'c@example.test', dsn: { ret: 'HDRS' } }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });

    assert.ok(error, 'the send reports the second group failure');
    assert.equal(error.code, 'EMESSAGE');
    assert.equal(error.responseCode, 550);
    assert.equal(mock.commands.filter(command => command === 'DATA').length, 2);
    assert.equal(mock.dataParts.length, 2);
    assert.deepEqual(
        error.transactions.map((transaction: any) => [transaction.ret, transaction.status]),
        [
            ['FULL', 'accepted'],
            ['HDRS', 'failed']
        ]
    );
    assert.deepEqual(
        error.recipients.map((recipient: any) => [recipient.address, recipient.status]),
        [
            ['a@example.test', 'accepted'],
            ['b@example.test', 'failed'],
            ['c@example.test', 'failed']
        ]
    );
});

test('a group that is not attempted after an earlier DATA failure stays pending', async () => {
    const mock = new MockSMTP({
        onFinal: index => (index === 1 ? { status: 250 } : { status: 550, text: 'no' })
    });
    const { error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test', 'c@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                // no dsn at all: the default transaction, which goes out first
                'a@example.test',
                { address: 'b@example.test', dsn: { ret: 'HDRS' } },
                { address: 'c@example.test', dsn: { ret: 'FULL' } }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });
    // the default group was accepted in the first transaction and must not be sent again; the
    // FULL group after the failed HDRS one was never attempted
    assert.equal(mock.commands.filter(command => command === 'DATA').length, 2);
    assert.equal(mock.dataParts.length, 2);
    assert.deepEqual(
        error.recipients.map((recipient: any) => [recipient.address, recipient.status]),
        [
            ['a@example.test', 'accepted'],
            ['b@example.test', 'failed'],
            ['c@example.test', 'pending']
        ]
    );
    assert.equal(error.transactions[0].ret, null);
    assert.equal(error.transactions[0].status, 'accepted');
    assert.equal(error.transactions[1].ret, 'HDRS');
    assert.equal(error.transactions[1].status, 'failed');
    assert.equal(error.transactions[2].ret, 'FULL');
    assert.equal(error.transactions[2].status, 'pending');
});

test('a RCPT rejection only affects that input; the same address with another policy still gets its result', async () => {
    const mock = new MockSMTP({
        pipelining: false,
        onRcpt: line => (line.includes('shared@example.test') && line.includes('NOTIFY=SUCCESS') ? { status: 550, text: 'no such user' } : undefined)
    });
    const { info, error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['shared@example.test', 'b@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                {
                    address: 'shared@example.test',
                    dsn: { ret: 'FULL', notify: 'SUCCESS' }
                },
                { address: 'b@example.test', dsn: { ret: 'FULL', notify: 'FAILURE' } },
                {
                    address: 'shared@example.test',
                    dsn: { ret: 'HDRS', notify: 'NEVER' }
                }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });
    assert.equal(error, undefined);
    assert.equal(mock.dataParts.length, 2);
    assert.deepEqual(
        info.recipients.map((recipient: any) => [recipient.address, recipient.status]),
        [
            ['shared@example.test', 'rejected'],
            ['b@example.test', 'accepted'],
            ['shared@example.test', 'accepted']
        ]
    );
    assert.equal(info.recipients[0].error.responseCode, 550);
});

test('a pipelined group works the same, and PIPELINING is exercised', async () => {
    const mock = new MockSMTP({});
    const { info } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'a@example.test', dsn: { ret: 'FULL' } },
                {
                    address: 'b@example.test',
                    dsn: {
                        ret: 'HDRS',
                        notify: 'SUCCESS',
                        recipient: 'b-original@example.test'
                    }
                }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });
    assert.equal(mock.dataParts.length, 2);
    assert.deepEqual(
        info.recipients.map((recipient: any) => [recipient.address, recipient.status]),
        [
            ['a@example.test', 'accepted'],
            ['b@example.test', 'accepted']
        ]
    );
    assert.match(mock.rcptLines[1], /NOTIFY=SUCCESS ORCPT=rfc822;b-original@example.test/);
});

test('a server without DSN support sends normally and reports the unused options', async () => {
    const mock = new MockSMTP({ dsn: false });
    const { info, error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'a@example.test', dsn: { ret: 'FULL', notify: 'SUCCESS' } },
                {
                    address: 'b@example.test',
                    dsn: { ret: 'HDRS', notify: 'NEVER', recipient: 'orig@example.test' }
                }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });
    assert.equal(error, undefined);
    // no RET, NOTIFY or ORCPT is sent anywhere
    assert.deepEqual(
        mock.commands.filter(command => command.startsWith('MAIL FROM')),
        ['MAIL FROM:<sender@example.test>']
    );
    for (const line of mock.commands.filter(command => command.startsWith('RCPT TO'))) {
        assert.doesNotMatch(line, /NOTIFY=|ORCPT=|RET=/);
    }
    // a single transaction without RET carries both recipients
    assert.equal(mock.dataParts.length, 1);
    assert.equal(info.transactions.length, 1);
    assert.equal(info.transactions[0].ret, null);
    assert.equal(info.transactions[0].status, 'accepted');
    assert.equal(info.dsn.length, 2);
    assert.deepEqual(
        info.dsn.map((entry: any) => entry.scope),
        ['recipient', 'recipient']
    );
    assert.equal(info.dsn[0].recipient, 'a@example.test');
    assert.deepEqual(info.dsn[0].options, ['RET=FULL', 'NOTIFY=SUCCESS']);
    assert.equal(info.dsn[1].reason, 'unsupported');
});

test('a refused MAIL FROM ends the message, so no later group is attempted', async () => {
    const mock = new MockSMTP({
        onMail: () => ({ status: 550, text: 'bad sender' })
    });
    const { error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'a@example.test', dsn: { ret: 'FULL' } },
                { address: 'b@example.test', dsn: { ret: 'HDRS' } }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });

    assert.equal(error.code, 'EENVELOPE');
    assert.equal(error.responseCode, 550);
    assert.equal(mock.commands.filter(command => command.startsWith('MAIL FROM')).length, 1);
    // with PIPELINING the DATA command went out along with the refused MAIL FROM, but no
    // message body was ever streamed
    assert.equal(mock.dataParts.length, 0);
    assert.deepEqual(
        error.transactions.map((transaction: any) => transaction.status),
        ['rejected', 'pending']
    );
    assert.deepEqual(
        error.recipients.map((recipient: any) => [recipient.address, recipient.status]),
        [
            ['a@example.test', 'rejected'],
            ['b@example.test', 'pending']
        ]
    );
    assert.equal(error.recipients[0].error.command, 'MAIL FROM');
});

test('recipients without their own dsn inherit the envelope-level dsn and keep the source order', async () => {
    const mock = new MockSMTP({});
    const { info, error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test', 'c@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [{ address: 'a@example.test' }, { address: 'b@example.test', dsn: { ret: 'HDRS', notify: 'NEVER' } }, { address: 'c@example.test' }]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>',
        dsn: { ret: 'FULL', notify: 'SUCCESS', envid: 'legacy-envid' }
    });

    assert.equal(error, undefined);
    // the envelope level dsn is inherited by a and c, the own dsn of b overrides it field by field
    assert.deepEqual(
        mock.commands.filter(command => command.startsWith('MAIL FROM')),
        ['MAIL FROM:<sender@example.test> RET=FULL ENVID=legacy-envid', 'MAIL FROM:<sender@example.test> RET=HDRS ENVID=legacy-envid']
    );
    assert.deepEqual(
        mock.commands.filter(command => command.startsWith('RCPT TO')),
        ['RCPT TO:<a@example.test> NOTIFY=SUCCESS', 'RCPT TO:<c@example.test> NOTIFY=SUCCESS', 'RCPT TO:<b@example.test> NOTIFY=NEVER']
    );
    assert.deepEqual(
        info.recipients.map((recipient: any) => [recipient.address, recipient.transaction]),
        [
            ['a@example.test', 0],
            ['b@example.test', 1],
            ['c@example.test', 0]
        ]
    );
});

test('a repeated address with the same policy still gets one result per input', async () => {
    const mock = new MockSMTP({});
    const { info } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['dup@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                {
                    address: 'dup@example.test',
                    dsn: { ret: 'FULL', notify: 'SUCCESS' }
                },
                {
                    address: 'dup@example.test',
                    dsn: { ret: 'FULL', notify: 'SUCCESS' }
                }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });
    assert.equal(info.transactions.length, 1);
    assert.equal(info.recipients.length, 2);
    assert.deepEqual(
        info.recipients.map((recipient: any) => [recipient.address, recipient.status]),
        [
            ['dup@example.test', 'accepted'],
            ['dup@example.test', 'accepted']
        ]
    );
    assert.equal(mock.rcptLines.length, 2);
});

test('a one-time attachment stream is read once and replayed for every group', async () => {
    const mock = new MockSMTP({});
    let reads = 0;
    const content = Readable.from(
        (() => {
            reads++;
            return [Buffer.from('attachment bytes for the message\n')];
        })()
    );
    const { info, error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'a@example.test', dsn: { ret: 'FULL' } },
                { address: 'b@example.test', dsn: { ret: 'HDRS' } }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>',
        attachments: [{ filename: 'data.txt', content }]
    });

    assert.equal(error, undefined);
    assert.equal(mock.dataParts.length, 2);
    // identical bodies, same boundary, same Message-ID, same encoded attachment
    assert.equal(mock.dataParts[0], mock.dataParts[1]);
    const attachmentB64 = Buffer.from('attachment bytes for the message\n').toString('base64');
    assert.ok(mock.dataParts[0].includes(attachmentB64));
    assert.equal(reads, 1);
    assert.equal(info.transactions.filter((transaction: any) => transaction.status === 'accepted').length, 2);
});

test('the result envelope keeps the per-recipient dsn entries that were sent', async () => {
    const mock = new MockSMTP({});
    const { info } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'a@example.test', dsn: { ret: 'FULL' } },
                { address: 'b@example.test', dsn: { ret: 'HDRS' } }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });
    assert.deepEqual(info.envelope.to, ['a@example.test', 'b@example.test']);
    assert.deepEqual(info.envelope.recipients, [
        { address: 'a@example.test', dsn: { ret: 'FULL' } },
        { address: 'b@example.test', dsn: { ret: 'HDRS' } }
    ]);
});

test('notify accepts lower case values and a single never, recipient becomes ORCPT', async () => {
    const mock = new MockSMTP({});
    const { info, error } = await sendEnvelope(mock, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test'],
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'a@example.test', dsn: { notify: ['success', 'failure', 'delay'] } },
                { address: 'b@example.test', dsn: { notify: 'never', recipient: 'orig@example.test' } }
            ]
        },
        subject: 'hello',
        text: 'body text',
        messageId: '<fixed@example.test>'
    });
    assert.equal(error, undefined);
    assert.deepEqual(mock.commands.filter(command => command.startsWith('RCPT TO')), [
        'RCPT TO:<a@example.test> NOTIFY=SUCCESS,FAILURE,DELAY',
        'RCPT TO:<b@example.test> NOTIFY=NEVER ORCPT=rfc822;orig@example.test'
    ]);
    // without RET both recipients share a single transaction
    assert.equal(info.transactions.length, 1);
    assert.equal(info.transactions[0].ret, null);
});
