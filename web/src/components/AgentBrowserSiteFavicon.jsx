import { useState } from 'react';
import { VsIcon } from './Icon.jsx';

export function AgentBrowserSiteFavicon({ favicon, size, className }) {
  const [failedSource, setFailedSource] = useState(null);
  return (
    <span className={className} aria-hidden="true">
      {favicon && favicon !== failedSource ? (
        <img
          key={favicon}
          src={favicon}
          alt=""
          draggable="false"
          referrerPolicy="no-referrer"
          onError={() => setFailedSource(favicon)}
        />
      ) : (
        <VsIcon name="globe" size={size} />
      )}
    </span>
  );
}
