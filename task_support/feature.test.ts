/**
 * Regression tests for per-recipient DSN delivery (RFC 3461). The SMTP peer is fully
 * in-memory (see ./memory-smtp.ts): no port is bound and no real mailbox is contacted.
 *
 * Run with the TypeScript resolve hook so the ".js" import specifiers resolve to the ".ts"
 * sources directly:
 *   node --import ./task_support/ts-hooks.mjs --test ./task_support/feature.test.ts
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Readable } from 'node:stream';
import SMTPConnection, {
    type SMTPConnectionOptions,
    type SMTPConnectionSendInfo,
    type SMTPEnvelope,
    type SMTPEnvelopeRecipient
} from '../src/smtp-connection/index.ts';
import nodemailer from '../src/nodemailer.ts';
import { createMemorySmtpPair, type MemorySmtpOptions, type MemorySmtpServer, type MemorySocket } from './memory-smtp.ts';

const MESSAGE = Buffer.from('Message-ID: <fixed-message-id@example.test>\r\nSubject: DSN routing\r\n\r\nhello body\r\n');

interface ConnectedPair {
    conn: SMTPConnection;
    server: MemorySmtpServer;
}

/** Builds an SMTPConnection over an in-memory socket pair and waits for the handshake */
function connect(serverOptions: MemorySmtpOptions = {}, connectionOptions: Partial<SMTPConnectionOptions> = {}): ConnectedPair {
    const { clientSocket, server } = createMemorySmtpPair({ dsn: true, pipelining: true, ...serverOptions });
    const conn = new SMTPConnection({
        connection: clientSocket as unknown as SMTPConnectionOptions['connection'],
        logger: false,
        ...connectionOptions
    });
    return { conn, server };
}

function ready(pair: ConnectedPair): Promise<void> {
    return new Promise((resolve, reject) => {
        pair.conn.connect(err => (err ? reject(err) : resolve()));
    });
}

function send(conn: SMTPConnection, envelope: SMTPEnvelope, message: string | Buffer | Readable = MESSAGE): Promise<SMTPConnectionSendInfo> {
    return new Promise((resolve, reject) => {
        conn.send(envelope, message, (err, info) => (err ? reject(err) : resolve(info)));
    });
}

/** Two recipients on different effective RET values, the second RET group fails its DATA step */
function twoGroupEnvelope(): SMTPEnvelope {
    return {
        from: 'sender@example.test',
        to: [
            { address: 'hdrs-a@example.test', dsn: { ret: 'HDRS', notify: ['failure'] } },
            { address: 'hdrs-b@example.test', dsn: { ret: 'HDRS', notify: ['success'] } },
            { address: 'full-a@example.test', dsn: { ret: 'FULL', notify: 'never' } },
            { address: 'full-b@example.test', dsn: { ret: 'FULL', notify: ['delay'] } }
        ]
    };
}

test('splits recipients into one transaction per effective RET and groups by RET', async () => {
    const pair = connect({ pipelining: true });
    await ready(pair);
    const info = await send(pair.conn, twoGroupEnvelope());

    assert.equal(info.dsnResult!.transactions.length, 2);
    assert.deepEqual(
        info.dsnResult!.transactions.map(t => t.ret),
        ['HDRS', 'FULL']
    );
    assert.deepEqual(info.dsnResult!.transactions[0].recipientIndices, [0, 1]);
    assert.deepEqual(info.dsnResult!.transactions[1].recipientIndices, [2, 3]);

    assert.deepEqual(
        pair.server.transactions.map(t => t.ret),
        ['HDRS', 'FULL']
    );
    // RET belongs to MAIL FROM, NOTIFY/ORCPT stay on the per-recipient RCPT TO
    const [hdrGroup, fullGroup] = pair.server.transactions;
    assert.ok(hdrGroup.rcpts.every(r => r.notify));
    assert.equal(fullGroup.rcpts.find(r => r.address === 'full-a@example.test')!.notify, 'NEVER');
    pair.conn.close();
});

test('recipient results stay in original input order, including a duplicated address with different policies', async () => {
    const pair = connect({ pipelining: true });
    await ready(pair);
    const envelope: SMTPEnvelope = {
        from: 'sender@example.test',
        to: [
            { address: 'dup@example.test', dsn: { ret: 'HDRS', notify: ['success'] } },
            { address: 'other@example.test', dsn: { ret: 'FULL', notify: 'never' } },
            { address: 'dup@example.test', dsn: { ret: 'FULL', notify: ['failure'] } }
        ]
    };
    const info = await send(pair.conn, envelope);

    assert.deepEqual(
        info.dsnResult!.recipients.map(r => r.address),
        ['dup@example.test', 'other@example.test', 'dup@example.test']
    );
    assert.deepEqual(info.dsnResult!.recipients.map(r => r.index), [0, 1, 2]);
    // the two occurrences of the same address land in different groups and are reported separately
    assert.notEqual(info.dsnResult!.recipients[0].group, info.dsnResult!.recipients[2].group);
    assert.equal(info.dsnResult!.recipients[0].dsn!.notify, 'SUCCESS');
    assert.equal(info.dsnResult!.recipients[2].dsn!.notify, 'FAILURE');
    assert.deepEqual(info.accepted, ['dup@example.test', 'other@example.test', 'dup@example.test']);
    pair.conn.close();
});

test('an RCPT TO rejection only fails the matching input entry', async () => {
    const pair = connect({ pipelining: true, rejectRecipients: new Set(['hdrs-b@example.test']) });
    await ready(pair);
    const info = await send(pair.conn, twoGroupEnvelope());

    const byAddress = Object.fromEntries(info.dsnResult!.recipients.map(r => [r.index, r]));
    assert.equal(byAddress[1].status, 'rcpt_rejected');
    assert.match(byAddress[1].error!.response!, /550/);
    for (const index of [0, 2, 3]) {
        assert.equal(byAddress[index].status, 'accepted');
    }
    // the transaction still delivered to its other accepted recipient
    assert.equal(info.dsnResult!.transactions[0].status, 'accepted');
    assert.deepEqual(info.rejected, ['hdrs-b@example.test']);
    pair.conn.close();
});

test('a later group DATA failure marks its recipients data_failed, leaves later groups not_attempted and never resends an accepted group', async () => {
    // the FULL group is the second transaction (index 2 on the 1-based server counter)
    const pair = connect({ pipelining: true, dataReply: transactionIndex => (transactionIndex === 2 ? 451 : 250) });
    await ready(pair);
    const info = await send(pair.conn, twoGroupEnvelope());

    const statuses = info.dsnResult!.recipients.map(r => r.status);
    assert.deepEqual(statuses, ['accepted', 'accepted', 'data_failed', 'data_failed']);
    assert.deepEqual(
        info.dsnResult!.transactions.map(t => t.status),
        ['accepted', 'data_failed']
    );
    // exactly two transactions: the accepted HDRS group went out once and was never replayed
    assert.equal(pair.server.transactions.length, 2);
    assert.equal(pair.server.transactions[0].dataAccepted, true);
    assert.equal(pair.server.transactions[1].dataAccepted, false);
    assert.match(info.dsnResult!.transactions[1].error!.response!, /451/);
    pair.conn.close();
});

test('when every RCPT TO of a group is rejected, the group is skipped but later groups still send', async () => {
    for (const pipelining of [true, false]) {
        const pair = connect({
            pipelining,
            // both HDRS recipients (the first group) are refused, the FULL group must still run
            rejectRecipients: new Set(['hdrs-a@example.test', 'hdrs-b@example.test'])
        });
        await ready(pair);
        const info = await send(pair.conn, twoGroupEnvelope());

        assert.deepEqual(
            info.dsnResult!.recipients.map(r => r.status),
            ['rcpt_rejected', 'rcpt_rejected', 'accepted', 'accepted'],
            `pipelining=${pipelining}`
        );
        assert.deepEqual(
            info.dsnResult!.transactions.map(t => t.status),
            ['rcpt_rejected', 'accepted'],
            `pipelining=${pipelining}`
        );
        // the refused group still opened MAIL/RCPT, but never carried the message; only the FULL
        // group received the MIME bytes (pipelining may still end an empty DATA transaction)
        assert.equal(pair.server.transactions.length, 2, `pipelining=${pipelining}`);
        assert.equal(pair.server.transactions[0].message.length, 0, `pipelining=${pipelining}`);
        assert.ok(pair.server.transactions[1].message.includes('hello body'), `pipelining=${pipelining}`);
        pair.conn.close();
    }
});

test('after a failure, a group that never ran is reported not_attempted', async () => {
    // three RET groups; the second fails, the third must stay not_attempted
    const envelope: SMTPEnvelope = {
        from: 'sender@example.test',
        to: [
            { address: 'g1@example.test', dsn: { ret: 'HDRS' } },
            { address: 'g2@example.test', dsn: { ret: 'FULL' } },
            { address: 'g3@example.test', dsn: { notify: ['failure'] } }
        ]
    };
    const pair = connect({ pipelining: true, dataReply: i => (i === 2 ? 554 : 250) });
    await ready(pair);
    const info = await send(pair.conn, envelope);

    assert.deepEqual(
        info.dsnResult!.transactions.map(t => t.status),
        ['accepted', 'data_failed', 'not_attempted']
    );
    assert.equal(info.dsnResult!.recipients[2].status, 'not_attempted');
    assert.equal(pair.server.transactions.length, 2);
    pair.conn.close();
});

test('works the same with PIPELINING disabled, sending commands one at a time', async () => {
    const pair = connect({ pipelining: false, rejectRecipients: new Set(['hdrs-b@example.test']) });
    await ready(pair);
    const info = await send(pair.conn, twoGroupEnvelope());

    assert.equal(info.dsnResult!.pipelining, false);
    assert.deepEqual(
        info.dsnResult!.transactions.map(t => t.ret),
        ['HDRS', 'FULL']
    );
    assert.equal(info.dsnResult!.recipients[1].status, 'rcpt_rejected');
    assert.deepEqual(
        info.dsnResult!.recipients.filter(r => r.status === 'accepted').map(r => r.address),
        ['hdrs-a@example.test', 'full-a@example.test', 'full-b@example.test']
    );
    pair.conn.close();
});

test('PIPELINING controls whether MAIL/RCPT/DATA leave in one batch or one at a time', async () => {
    const pipelined = connect({ pipelining: true });
    await ready(pipelined);
    await send(pipelined.conn, twoGroupEnvelope());
    // with PIPELINING, one transaction's MAIL FROM, both RCPT TO and DATA are corked together
    const batched = pipelined.server.commandBatches.find(batch => batch[0] === 'MAIL');
    assert.deepEqual(batched, ['MAIL', 'RCPT', 'RCPT', 'DATA']);
    pipelined.conn.close();

    const sequential = connect({ pipelining: false });
    await ready(sequential);
    await send(sequential.conn, twoGroupEnvelope());
    // without PIPELINING each envelope command waits for its reply, so they never share a batch
    for (const batch of sequential.server.commandBatches) {
        if (batch[0] === 'MAIL' || batch[0] === 'RCPT' || batch[0] === 'DATA') {
            assert.equal(batch.length, 1);
        }
    }
    sequential.conn.close();
});

test('keeps normal single-transaction behavior and reports unused DSN options when the server has no DSN extension', async () => {
    const pair = connect({ dsn: false, pipelining: true });
    await ready(pair);
    const info = await send(pair.conn, twoGroupEnvelope());

    // without DSN there is no RET to split on, one transaction carries every recipient
    assert.equal(info.dsnResult!.transactions.length, 1);
    assert.equal(info.dsnResult!.dsnSupported, false);
    assert.equal(pair.server.transactions.length, 1);
    assert.equal(pair.server.transactions[0].ret, null);
    assert.ok(pair.server.transactions[0].rcpts.every(r => r.notify === null && r.orcpt === null));
    assert.ok(info.dsnResult!.dsnWarnings[0].includes('DSN'));
    assert.ok(info.dsnResult!.recipients.every(r => r.status === 'accepted'));
    pair.conn.close();
});

test('every RET group streams byte-identical MIME with the same Message-ID', async () => {
    const pair = connect({ pipelining: true });
    await ready(pair);
    await send(pair.conn, twoGroupEnvelope());

    const [first, second] = pair.server.transactions;
    assert.ok(first.message.equals(second.message));
    assert.match(first.message.toString(), /Message-ID: <fixed-message-id@example.test>/);
    assert.match(second.message.toString(), /Message-ID: <fixed-message-id@example.test>/);
    pair.conn.close();
});

test('a one-shot readable attachment source is read once and replayed to every group', async () => {
    const pair = connect({ pipelining: false });
    await ready(pair);
    let reads = 0;
    const oneShot = new Readable({
        read() {
            reads++;
            this.push(Buffer.from('ONE-SHOT-ATTACHMENT'));
            this.push(null);
        }
    });
    const info = await send(pair.conn, twoGroupEnvelope(), oneShot);

    assert.equal(reads, 1, 'the source stream must be consumed a single time');
    assert.equal(info.dsnResult!.transactions.length, 2);
    // at the connection level the buffered bytes are replayed as-is (dot-stuffing aside), so
    // every group must contain the one-shot content
    for (const transaction of pair.server.transactions) {
        assert.ok(transaction.message.includes('ONE-SHOT-ATTACHMENT'));
    }
    pair.conn.close();
});

test('recipients inherit envelope-level DSN fields they do not override', async () => {
    const pair = connect({ pipelining: true });
    await ready(pair);
    const envelope: SMTPEnvelope = {
        from: 'sender@example.test',
        dsn: { ret: 'HDRS', notify: ['failure'], recipient: 'default-orcpt@example.test' },
        to: [
            { address: 'override-notify@example.test', dsn: { notify: ['success'] } },
            { address: 'override-ret@example.test', dsn: { ret: 'FULL' } },
            'inherits-all@example.test'
        ]
    };
    const info = await send(pair.conn, envelope);

    assert.deepEqual(info.dsnResult!.recipients.map(r => r.dsn && r.dsn.orcpt), [
        'rfc822;default-orcpt@example.test',
        'rfc822;default-orcpt@example.test',
        'rfc822;default-orcpt@example.test'
    ]);
    assert.equal(info.dsnResult!.recipients[0].dsn!.notify, 'SUCCESS');
    assert.equal(info.dsnResult!.recipients[0].dsn!.ret, 'HDRS');
    assert.equal(info.dsnResult!.recipients[1].dsn!.ret, 'FULL');
    assert.equal(info.dsnResult!.recipients[1].dsn!.notify, 'FAILURE');
    assert.equal(info.dsnResult!.recipients[2].dsn!.notify, 'FAILURE');

    const wire = pair.server.transactions.flatMap(t => t.rcpts);
    assert.equal(wire.find(r => r.address === 'override-notify@example.test')!.notify, 'SUCCESS');
    assert.equal(wire.find(r => r.address === 'inherits-all@example.test')!.orcpt, 'rfc822;default-orcpt@example.test');
    pair.conn.close();
});

test('legacy envelope-level DSN keeps the single-transaction behavior', async () => {
    const pair = connect({ pipelining: false });
    await ready(pair);
    const info = await send(pair.conn, {
        from: 'sender@example.test',
        to: ['a@example.test', 'b@example.test'],
        dsn: { ret: 'HDRS', envid: 'ENVELOPE-ID', notify: ['failure', 'delay'], recipient: 'orig@example.test' }
    });

    assert.equal(info.dsnResult, undefined);
    assert.equal(pair.server.transactions.length, 1);
    const transaction = pair.server.transactions[0];
    assert.equal(transaction.ret, 'HDRS');
    assert.equal(transaction.envid, 'ENVELOPE-ID');
    assert.ok(transaction.rcpts.every(r => r.notify === 'FAILURE,DELAY' && r.orcpt === 'rfc822;orig@example.test'));
    pair.conn.close();
});

test('plain string recipients still send without a DSN split', async () => {
    const pair = connect({ pipelining: true });
    await ready(pair);
    const info = await send(pair.conn, { from: 'sender@example.test', to: ['one@example.test', 'two@example.test'] });
    assert.equal(info.dsnResult, undefined);
    assert.equal(pair.server.transactions.length, 1);
    assert.deepEqual(info.accepted, ['one@example.test', 'two@example.test']);
    pair.conn.close();
});

test('rejects invalid DSN input before opening a transaction', async () => {
    const pair = connect({ pipelining: true });
    await ready(pair);
    await assert.rejects(
        () =>
            send(pair.conn, {
                from: 'sender@example.test',
                to: [{ address: 'x@example.test', dsn: { notify: ['never', 'failure'] } }]
            }),
        (err: Error & { code?: string }) => err.code === 'EENVELOPE'
    );
    await assert.rejects(
        () => send(pair.conn, { from: 'sender@example.test', to: [{ address: 'x@example.test', dsn: { ret: 'BOGUS' } }] }),
        (err: Error & { code?: string }) => err.code === 'EENVELOPE'
    );
    assert.equal(pair.server.transactions.length, 0);
    pair.conn.close();
});

test('transport level: Bcc stays out of the MIME headers and DSN parameters never reach To/Cc/Bcc', async () => {
    const { clientSocket, server } = createMemorySmtpPair({ dsn: true, pipelining: true });
    const transport = nodemailer.createTransport({
        getSocket: (_options, callback) => callback(null, { connection: clientSocket as unknown as MemorySocket }),
        logger: false
    } as never);

    const info = await transport.sendMail({
        from: 'sender@example.test',
        to: 'visible-to@example.test',
        cc: 'visible-cc@example.test',
        bcc: 'hidden-bcc@example.test',
        subject: 'headers must not carry DSN internals',
        text: 'body',
        messageId: '<transport-fixed@example.test>',
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'visible-to@example.test', dsn: { ret: 'HDRS', notify: ['failure'] } },
                { address: 'visible-cc@example.test', dsn: { ret: 'HDRS', notify: ['success'] } },
                { address: 'hidden-bcc@example.test', dsn: { ret: 'FULL', notify: 'never' } }
            ]
        }
    });

    assert.equal(info.dsnResult.transactions.length, 2);
    for (const transaction of server.transactions) {
        const raw = transaction.message.toString();
        assert.doesNotMatch(raw, /^bcc:/im);
        assert.doesNotMatch(raw, /notify=/im);
        assert.doesNotMatch(raw, /orcpt=/im);
        assert.doesNotMatch(raw, /ret=/im);
        assert.match(raw, /^to: visible-to@example\.test/im);
        assert.match(raw, /^cc: visible-cc@example\.test/im);
        assert.match(raw, /Message-ID: <transport-fixed@example.test>/);
    }
    // the Bcc recipient is still delivered, in its own RET group
    const allRcpts = server.transactions.flatMap(t => t.rcpts.map(r => r.address));
    assert.ok(allRcpts.includes('hidden-bcc@example.test'));
    transport.close();
});

test('transport level: a one-shot stream attachment is built once and replayed identically to every RET group', async () => {
    const { clientSocket, server } = createMemorySmtpPair({ dsn: true, pipelining: true });
    const transport = nodemailer.createTransport({
        getSocket: (_options, callback) => callback(null, { connection: clientSocket as unknown as MemorySocket }),
        logger: false
    } as never);

    let reads = 0;
    const oneShot = new Readable({
        read() {
            reads++;
            this.push(Buffer.from('STREAM-ATTACHMENT-CONTENT'));
            this.push(null);
        }
    });

    await transport.sendMail({
        from: 'sender@example.test',
        to: 'a@example.test',
        subject: 'stream attachment across groups',
        text: 'body',
        messageId: '<stream-fixed@example.test>',
        attachments: [{ filename: 'stream.txt', content: oneShot, contentType: 'text/plain' }],
        envelope: {
            from: 'sender@example.test',
            to: [
                { address: 'a@example.test', dsn: { ret: 'HDRS', notify: ['failure'] } },
                { address: 'b@example.test', dsn: { ret: 'FULL', notify: 'never' } }
            ]
        }
    });

    assert.equal(reads, 1, 'the attachment stream is read a single time');
    assert.equal(server.transactions.length, 2);
    const encoded = Buffer.from('STREAM-ATTACHMENT-CONTENT').toString('base64');
    for (const transaction of server.transactions) {
        assert.ok(transaction.message.includes(encoded));
        assert.match(transaction.message.toString(), /Message-ID: <stream-fixed@example.test>/);
    }
    assert.ok(server.transactions[0].message.equals(server.transactions[1].message));
    transport.close();
});

test('transport level: per-recipient DSN results are ordered like the envelope input', async () => {
    const { clientSocket } = createMemorySmtpPair({ dsn: true, pipelining: true, rejectRecipients: new Set(['full-b@example.test']) });
    const transport = nodemailer.createTransport({
        getSocket: (_options, callback) => callback(null, { connection: clientSocket as unknown as MemorySocket }),
        logger: false
    } as never);

    const recipients = twoGroupEnvelope().to as SMTPEnvelopeRecipient[];
    const info = await transport.sendMail({
        from: 'sender@example.test',
        to: recipients.filter(r => r.address !== 'full-b@example.test').map(r => r.address),
        subject: 'ordering',
        text: 'body',
        envelope: twoGroupEnvelope()
    });

    assert.deepEqual(
        info.dsnResult.recipients.map((r: { address: string }) => r.address),
        recipients.map(r => r.address)
    );
    assert.equal(info.dsnResult.recipients.find((r: { address: string }) => r.address === 'full-b@example.test')!.status, 'rcpt_rejected');
    transport.close();
});
