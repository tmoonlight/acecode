// 打开着的 PPT。留多久、什么时候存见 openDocuments.js。
import { createOpenDocuments } from '../openDocuments.js';
import { SlideEditorStore } from './editorStore.js';

export const createSlideDocuments = ({ create = (...args) => new SlideEditorStore(...args), ...options } = {}) =>
  createOpenDocuments({ create, ...options });

export const slideDocuments = createSlideDocuments();
