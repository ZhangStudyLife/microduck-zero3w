import path from 'node:path'
import tailwindcss from '@tailwindcss/vite'
import react from '@vitejs/plugin-react'
import { defineConfig } from 'vite'

export default defineConfig({
  plugins: [react(), tailwindcss()],
  resolve: {
    alias: {
      '@': path.resolve(__dirname, 'src'),
      '#': path.resolve(__dirname, 'src'),
    },
  },
  define: {
    'process.env.NODE_ENV': JSON.stringify('production'),
  },
  build: {
    outDir: path.resolve(__dirname, '../static'),
    emptyOutDir: false,
    cssCodeSplit: false,
    minify: 'terser',
    terserOptions: {
      mangle: {
        reserved: ['$'],
      },
    },
    rollupOptions: {
      input: path.resolve(__dirname, 'src/main.tsx'),
      output: {
        format: 'iife',
        name: 'MicroDuckView',
        inlineDynamicImports: true,
        entryFileNames: 'view.js',
        assetFileNames: (info) =>
          info.names?.some((n) => n.endsWith('.css')) ? 'view.css' : '[name][extname]',
      },
    },
  },
})
