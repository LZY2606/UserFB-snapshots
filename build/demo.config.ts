import {defineConfig} from 'vite';
import {resolve} from 'node:path';
import pkg from "../package.json" with {type: 'json'};

export default defineConfig({
    base: '',
    define: {
        VERSION: JSON.stringify(pkg.version)
    },
    build: {
        rolldownOptions: {
            input: {
                main: resolve(__dirname, '../index.html'),
                draft: resolve(__dirname, '../draft.html')
            }
        }
    }
});
