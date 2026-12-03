import assert from 'node:assert/strict';
import {createActor,createMachine} from '../packages/core/src/index.ts';
const machine=createMachine({initial:'idle',states:{idle:{on:{GO:{target:'done'}}},done:{}}});
const actor=createActor(machine).start();assert.equal(actor.getSnapshot().value,'idle');actor.send({type:'GO'});assert.equal(actor.getSnapshot().value,'done');actor.stop();console.log('XSTATE_SOURCE_BASELINE_OK');
