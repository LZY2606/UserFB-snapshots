'use strict';

const numberRegex = /^[0-9.]{1,}$/;

module.exports = class IrcCommand {
    constructor(command, data) {
        this.command = command += '';
        // params is a plain array of strings from the parser; slice() is an
        // equivalent shallow copy but keep _.clone() for anything non-array
        // (tests also construct commands from partial data without params).
        this.params = Array.isArray(data.params) ? data.params.slice() : data.params;
        // The parser's tag object only holds enumerable own string properties,
        // so a spread copies the same keys/values as _.clone() (both produce a
        // normal-prototype object) while avoiding the generic clone helper.
        // _.clone() passes null/undefined through unchanged, so do the same.
        this.tags = (data.tags == null) ? data.tags : { ...data.tags };

        this.prefix = data.prefix;
        this.nick = data.nick;
        this.ident = data.ident;
        this.hostname = data.hostname;
    }

    getTag(tag_name) {
        return this.tags[tag_name.toLowerCase()];
    }

    getServerTime() {
        const timeTag = this.getTag('time');

        // Explicitly return undefined if theres no time
        // or the value is an empty string
        if (!timeTag) {
            return undefined;
        }

        // If parsing fails for some odd reason, also fallback to
        // undefined, instead of returning NaN
        const time = Date.parse(timeTag) || undefined;

        // Support for znc.in/server-time unix timestamps
        if (!time && numberRegex.test(timeTag)) {
            return new Date(timeTag * 1000).getTime();
        }

        return time;
    }
};
