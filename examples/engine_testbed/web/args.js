// Turns ?scene=draws&backend=webgl1 into command-line arguments.
Module['arguments'] = Array.from(new URLSearchParams(location.search)).flatMap(([k, v]) => v ? ['--' + k, v] : ['--' + k]);
