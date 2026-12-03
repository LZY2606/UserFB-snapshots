/**
 * Usage example: per-recipient DSN delivery notifications.
 *
 * Run it with (no network and no real mailbox involved, the SMTP peer is in-memory):
 *   node --import ./task_support/ts-hooks.mjs ./task_support/example.ts
 *
 * Each envelope.to recipient can be an object with an `address` and its own `dsn` policy.
 * RET is a MAIL FROM parameter, so recipients with a different effective RET are sent in
 * separate SMTP transactions over the same connection. The MIME message is built once and
 * every transaction streams the identical bytes (and Message-ID).
 */
import nodemailer from '../src/nodemailer.ts';
import { createMemorySmtpPair } from './memory-smtp.ts';

// the second RET group fails its DATA step on purpose to show per-transaction reporting
const { clientSocket, server } = createMemorySmtpPair({
    dsn: true,
    pipelining: true,
    rejectRecipients: new Set(['bounce@example.test']),
    dataReply: transactionIndex => (transactionIndex === 2 ? 451 : 250)
});

const transporter = nodemailer.createTransport({
    // hand the in-memory socket to the transport instead of opening a real connection
    getSocket: (_options, callback) => callback(null, { connection: clientSocket }),
    logger: false
} as never);

const info: any = await transporter.sendMail({
    from: 'sender@example.test',
    to: 'ops@example.test',
    bcc: 'hidden@example.test',
    subject: 'Per-recipient DSN example',
    text: 'One logical message, several DSN policies.',
    messageId: '<example-fixed-id@example.test>',
    envelope: {
        from: 'sender@example.test',
        to: [
            // two HDRS recipients share the first transaction
            { address: 'ops@example.test', dsn: { ret: 'HDRS', notify: ['failure', 'delay'], recipient: 'orig-ops@example.test' } },
            { address: 'bounce@example.test', dsn: { ret: 'HDRS', notify: 'never' } },
            // FULL recipients form a second transaction; this is the group the server fails
            { address: 'archive@example.test', dsn: { ret: 'FULL', notify: ['success'] } },
            // a Bcc recipient, still delivered but never written to a MIME header
            { address: 'hidden@example.test', dsn: { ret: 'FULL', notify: ['failure'] } }
        ]
    }
});

console.log('Message-ID:', info.messageId);
console.log('\nPer-recipient results (original input order):');
for (const recipient of info.dsnResult.recipients) {
    const dsn = recipient.dsn ? `ret=${recipient.dsn.ret ?? '-'} notify=${recipient.dsn.notify ?? '-'} orcpt=${recipient.dsn.orcpt ?? '-'}` : 'no dsn';
    console.log(`  #${recipient.index} ${recipient.address} -> ${recipient.status} (group ${recipient.group}) [${dsn}]` + (recipient.error ? ` error=${recipient.error.response}` : ''));
}

console.log('\nPer-transaction (RET group) results:');
for (const transaction of info.dsnResult.transactions) {
    console.log(`  group ${transaction.index} RET=${transaction.ret ?? '(none)'} -> ${transaction.status}` + (transaction.error ? ` error=${transaction.error.response}` : ` response=${transaction.response}`));
}

console.log('\nWhat the server actually received:');
for (const transaction of server.transactions) {
    console.log(`  transaction ${transaction.index}: MAIL RET=${transaction.ret ?? '(none)'}, RCPT=${transaction.rcpts.map(r => `${r.address}[NOTIFY=${r.notify ?? '-'}]`).join(', ')}`);
}

transporter.close();
